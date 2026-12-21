"""Own one JSONL debugger and its reproducible command history."""
import asyncio
import hashlib
import json
import re
import shutil
import tempfile
from pathlib import Path
from uuid import uuid4

import anyio


def token(value):
    value = str(value)
    if not value or any(c.isspace() or ord(c) < 32 for c in value):
        raise ValueError("Expected a single debugger argument")
    return value


def image_name(name):
    if not re.fullmatch(r"[A-Za-z0-9_-][A-Za-z0-9_.-]*\.ppm", name):
        raise ValueError("Use a simple .ppm filename inside the session artifact directory")
    return name


def validate_command(line):
    if (not line.strip() or line.lstrip().startswith("#") or
            any((c.isspace() or ord(c) < 32) and c not in " \t" for c in line)):
        raise ValueError("Each command must be one nonblank, noncomment line")
    if len(line.encode()) > 4095:
        raise ValueError("Command exceeds zeal-headless line limit")
    parts = line.split()
    op = parts[0]
    if op in ("c", "continue", "quit") or (op in ("so", "step_over") and len(parts) == 1):
        raise ValueError("Use bounded run/until/step_over, or close_session to end the guest")
    if (op == "screenshot" and len(parts) == 2) or (op == "frame" and len(parts) == 3):
        image_name(parts[-1])
        return parts[-1]
    return None


async def identify(source, dest=None):
    digest = hashlib.sha256()
    with source.open("rb") as inp:
        out = dest.open("xb") if dest else None
        try:
            while chunk := inp.read(1024 * 1024):
                digest.update(chunk)
                if out:
                    out.write(chunk)
                await asyncio.sleep(0)
        finally:
            if out:
                out.close()
    return digest.hexdigest()


class Session:
    def __init__(self, emulator, timeout, artifacts):
        self.id = uuid4().hex
        self.emulator = emulator
        self.timeout = timeout
        self.artifacts = artifacts / self.id
        self.artifacts.mkdir(parents=True, mode=0o700)
        self.temp = tempfile.TemporaryDirectory(prefix="zeal-guest-")
        self.work = Path(self.temp.name)
        self.log = self.artifacts / "transcript.jsonl"
        self.replay = self.artifacts / "commands.txt"
        self.replay.touch()
        self.proc = self.reader = None
        self.tail = bytearray()
        self.lock = asyncio.Lock()
        self.sequence = 0
        self.ended = False
        self.inflight = self.last_confirmed = None

    def record(self, **event):
        with self.log.open("a", encoding="utf8") as out:
            out.write(json.dumps(event, ensure_ascii=True) + "\n")

    async def launch(self, media, hostfs, rtc_start):
        async with asyncio.timeout(self.timeout):
            args = [self.emulator, "--isolated", "--format=jsonl"]
            inputs = {}
            for flag, value in media.items():
                if value is None:
                    continue
                source = Path(value).resolve(strict=True)
                if not source.is_file():
                    raise ValueError(f"Expected a file for {flag}: {source}")
                dest = self.work / (flag + ".input")
                digest = await identify(source, dest)
                args.extend(["--" + flag, str(dest)])
                inputs[flag] = {"source": str(source), "sha256": digest}
            if hostfs is not None:
                hostfs = str(Path(hostfs).resolve(strict=True))
                if not Path(hostfs).is_dir():
                    raise ValueError("HostFS must be a directory")
                args += ["--hostfs", hostfs]
            if rtc_start is not None:
                args += ["--rtc-start", str(rtc_start)]
            self.record(event="launch", emulator=self.emulator, inputs=inputs,
                        hostfs=hostfs, rtc_start=rtc_start, workspace=str(Path.cwd()))
            self.proc = await asyncio.create_subprocess_exec(
                *args, cwd=self.work, stdin=asyncio.subprocess.PIPE,
                stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.PIPE,
                limit=4 * 1024 * 1024)
            self.reader = asyncio.create_task(self.drain())
            info = await self.request("info")
            if not info["ok"] or not isinstance(info["data"], dict) or info["data"].get("protocol_version") != 1:
                raise ValueError("Expected zeal-headless JSONL protocol version 1")
            help_reply = await self.request("help")
            if not help_reply["ok"]:
                raise ValueError("Debugger command discovery failed")
            return {"session_id": self.id, "workspace": str(Path.cwd()),
                    "artifacts": str(self.artifacts), "info": info["data"],
                    "commands": help_reply.get("text", "")}

    async def drain(self):
        while data := await self.proc.stderr.read(8192):
            self.tail.extend(data)
            del self.tail[:-16384]

    async def request(self, line):
        self.inflight = line
        self.sequence += 1
        self.proc.stdin.write((line + "\n").encode())
        await self.proc.stdin.drain()
        raw = await self.proc.stdout.readline()
        if not raw:
            raise EOFError("Debugger closed stdout")
        row = json.loads(raw)
        if (not isinstance(row, dict) or row.get("seq") != self.sequence
                or type(row.get("ok")) is not bool or "data" not in row):
            raise ValueError("Malformed or out-of-sequence debugger reply")
        if row["ok"] is False and not isinstance(row.get("error"), str):
            raise ValueError("Malformed debugger error")
        self.last_confirmed, self.inflight = line, None
        self.record(event="reply", command=line, reply=row)
        with self.replay.open("a", encoding="utf8") as out:
            out.write(line + "\n")
        return row

    async def execute(self, lines, *, disassemble_at_pc=False):
        if not lines:
            raise ValueError("At least one command is required")
        images = [validate_command(line) for line in lines]
        results = []
        # A deadline while waiting for the lock belongs to the waiter; the
        # owner of the lock alone may tear down a dispatched request.
        async with asyncio.timeout(self.timeout) as deadline:
            async with self.lock:
                if self.ended:
                    raise ValueError("Session ended; use close_session for its transcript")
                try:
                    pc = None
                    for line, image in zip(lines, images):
                        if disassemble_at_pc and line.startswith("u @pc "):
                            line = line.replace("@pc", str(pc), 1)
                        row = await self.request(line)
                        if disassemble_at_pc and line == "regs" and row["ok"]:
                            pc = row["data"]["pc"]
                        entry = {"command": line, "reply": row}
                        results.append(entry)
                        data = row["data"]
                        if isinstance(data, dict) and data.get("reason") in ("exit", "fatal"):
                            await self.finish("guest " + data["reason"])
                            break
                        if not row["ok"]:
                            break
                        if image:
                            output = self.artifacts / image
                            shutil.copyfile(self.work / image, output)
                            entry["artifact"] = str(output)
                except (Exception, asyncio.CancelledError) as exc:
                    reason = "Host deadline expired" if deadline.expired() else str(exc) or type(exc).__name__
                    with anyio.CancelScope(shield=True):
                        await self.finish(reason)
                    if isinstance(exc, asyncio.CancelledError) and not deadline.expired():
                        raise
                    return {**self.summary(), "error": reason, "results": results,
                            "skipped": lines[len(results) + int(self.inflight is not None):]}
                return {"session_id": self.id, "available": not self.ended and self.proc.returncode is None,
                        "results": results, "skipped": lines[len(results):]}

    def summary(self):
        return {"session_id": self.id, "available": False, "last_confirmed": self.last_confirmed,
                "unknown_outcome": self.inflight, "exit_code": self.proc.returncode if self.proc else None,
                "stderr_tail": self.tail.decode(errors="replace"),
                "transcript": str(self.log), "replay": str(self.replay), "artifacts": str(self.artifacts)}

    async def finish(self, reason):
        if self.ended:
            return
        if self.proc:
            if self.proc.stdin:
                self.proc.stdin.close()
            # Keep draining stdout: wait() alone can deadlock on a full pipe.
            async def reap():
                while await self.proc.stdout.read(65536):
                    pass
                await self.proc.wait()
            try:
                await asyncio.wait_for(reap(), 0.5)
            except TimeoutError:
                if self.proc.returncode is None:
                    try:
                        self.proc.kill()
                    except ProcessLookupError:
                        pass
                await reap()
            if self.reader:
                await self.reader
        self.temp.cleanup()
        self.ended = True
        self.record(event="end", reason=reason, **self.summary())
