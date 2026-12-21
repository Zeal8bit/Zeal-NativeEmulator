"""Stdio MCP tools backed by a locally installed zeal-headless executable."""
import argparse
import asyncio
import math
import shutil
import tempfile
from contextlib import asynccontextmanager
from pathlib import Path
from typing import Annotated, Literal

import anyio
from mcp.server.fastmcp import FastMCP
from pydantic import Field

from .session import Session, image_name, token

Budget = Annotated[int, Field(gt=0, le=2**64-1)]
Address = str | int
View = Literal["registers", "mmu", "disassembly", "trace", "stack"]


def build_server(emulator, timeout):
    sessions = {}

    @asynccontextmanager
    async def lifetime(server):
        try:
            yield {}
        finally:
            with anyio.CancelScope(shield=True):
                await asyncio.gather(*(s.finish("connection closed") for s in sessions.values()))

    server = FastMCP("zeal", lifespan=lifetime,
                     instructions="Start a guest, then reuse its session_id across calls. "
                     "Use bounded execution and inspect the paused state after an unexpected stop.")

    def get(session_id):
        if session_id not in sessions:
            raise ValueError("Unknown or closed session ID")
        return sessions[session_id]

    async def batch(session_id, lines, **options):
        session = get(session_id)
        try:
            return await session.execute(lines, **options)
        except TimeoutError:
            raise ValueError("Deadline expired waiting for the session; no command dispatched") from None

    async def one(session_id, line):
        result = await batch(session_id, [line])
        if "error" in result:
            return result
        entry = result["results"][0]
        return {"session_id": session_id, "available": result["available"], **entry["reply"],
                **({"artifact": entry["artifact"]} if "artifact" in entry else {})}

    @server.tool()
    async def start_session(rom: str, symbol_map: str | None = None, hostfs: str | None = None,
                            eeprom: str | None = None, tf: str | None = None, cf: str | None = None,
                            rtc_start: Annotated[int, Field(ge=946684800, le=4102444799)] | None = None,
                            artifact_dir: str | None = None) -> dict:
        """Boot a private copy of a ROM, paused. Paths are local to the server; explicit HostFS is writable."""
        artifacts = Path(artifact_dir).resolve() if artifact_dir else Path(tempfile.gettempdir())
        session = Session(emulator, timeout, artifacts)
        media = {"rom": rom, "map": symbol_map, "eeprom": eeprom, "tf": tf, "cf": cf}
        try:
            result = await session.launch(media, hostfs, rtc_start)
        except BaseException as exc:
            with anyio.CancelScope(shield=True):
                await session.finish("startup failed")
            if isinstance(exc, asyncio.CancelledError):
                raise
            raise ValueError(f"Startup failed ({type(exc).__name__}): {exc}; "
                             f"{session.summary()['stderr_tail']} [transcript: {session.log}]") from exc
        sessions[session.id] = session
        return result

    @server.tool()
    async def run_until(session_id: str, target: Address, max_tstates: Budget) -> dict:
        """Advance to the next visit to a logical address or map symbol; inspect data.reason on interruption."""
        return await one(session_id, f"until {token(target)} {max_tstates}")

    @server.tool()
    async def advance(session_id: str, mode: Literal["run", "step", "step_over"],
                      max_tstates: Budget | None = None) -> dict:
        """Step once, run for a budget, or step over with a budget. Watch stops identify the access and writer PC."""
        if mode == "step":
            if max_tstates is not None:
                raise ValueError("step executes exactly one instruction and takes no budget")
            return await one(session_id, "s")
        if max_tstates is None:
            raise ValueError("A positive max_tstates is required")
        return await one(session_id, f"{mode} {max_tstates}")

    @server.tool()
    async def inspect_state(session_id: str, views: list[View], address: Address | None = None,
                            instruction_count: Annotated[int, Field(ge=1, le=64)] = 8,
                            trace_count: Annotated[int, Field(ge=1, le=4096)] = 16) -> dict:
        """Inspect selected views together at one pause. Disassembly starts at PC unless an address is supplied."""
        if not views or len(set(views)) != len(views):
            raise ValueError("Select one or more distinct views")
        from_pc = address is None and "disassembly" in views
        order = (["registers"] + [v for v in views if v != "registers"]) if from_pc else views
        commands = {"registers": "regs", "mmu": "mmu", "stack": "stack",
                    "trace": f"trace {trace_count}",
                    "disassembly": f"u {token(address) if address is not None else '@pc'} {instruction_count}"}
        result = await batch(session_id, [commands[v] for v in order], disassemble_at_pc=from_pc)
        if "error" in result:
            return result
        entries = result.pop("results")
        result["views"] = {view: entry["reply"] for view, entry in zip(order, entries) if view in views}
        result["ok"] = all(entry["reply"]["ok"] for entry in entries)
        if not result["ok"]:
            result["failure"] = entries[-1]
        return result

    @server.tool()
    async def read_memory(session_id: str, address: Address, count: Annotated[int, Field(ge=1, le=256)] = 1) -> dict:
        """Read mapped guest bytes at a logical address or symbol."""
        return await one(session_id, f"rb {token(address)} {count}")

    @server.tool()
    async def watch_memory(session_id: str, address: Address, action: Literal["set", "clear"],
                           access: Literal["read", "write", "both"] = "write") -> dict:
        """Set or clear a watch without advancing. Follow with advance to find the instruction touching memory."""
        addr = token(address)
        modes = {"read": "r", "write": "w", "both": "rw"}
        return await one(session_id, f"wp {addr} {modes[access]}" if action == "set" else f"wc {addr}")

    @server.tool()
    async def sample_checkpoint(session_id: str, target: Address, hits: Annotated[int, Field(ge=1, le=65536)],
                                max_tstates: Budget) -> dict:
        """Collect cycle stamps at repeated visits using one total budget; interrupted results retain partial samples."""
        return await one(session_id, f"sample {token(target)} {hits} {max_tstates}")

    @server.tool()
    async def capture_frame(session_id: str, max_tstates: Budget, filename: str | None = None) -> dict:
        """Capture a complete scanout and its CRC32; optionally save a PPM in this session's artifact directory."""
        suffix = " " + image_name(filename) if filename is not None else ""
        return await one(session_id, f"frame {max_tstates}{suffix}")

    @server.tool()
    async def send_key(session_id: str, key: str, action: Literal["press", "release", "tap"]) -> dict:
        """Queue a guest keyboard event. Advance separately to let the guest poll it."""
        return await one(session_id, f"{action} {token(key)}")

    @server.tool()
    async def execute(session_id: str, commands: list[str]) -> dict:
        """Run advanced console commands or replay a batch. Stop on first error. Use close_session instead of quit."""
        return await batch(session_id, commands)

    @server.tool()
    async def close_session(session_id: str) -> dict:
        """Reap the guest and return the transcript, confirmed replay stream and artifact paths."""
        session = get(session_id)
        async with asyncio.timeout(timeout):
            async with session.lock:
                with anyio.CancelScope(shield=True):
                    await session.finish("closed by client")
                sessions.pop(session_id, None)
                return session.summary()

    return server


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--emulator", default="zeal-headless", help="Path or PATH name of zeal-headless")
    parser.add_argument("--timeout", type=float, default=30, help="Wall-clock seconds per call")
    args = parser.parse_args()
    if not math.isfinite(args.timeout) or args.timeout <= 0:
        parser.error("timeout must be positive and finite")
    exe = shutil.which(args.emulator)
    if not exe:
        parser.error(f"Cannot find executable {args.emulator!r}; pass --emulator PATH")
    build_server(str(Path(exe).resolve()), args.timeout).run(transport="stdio")
