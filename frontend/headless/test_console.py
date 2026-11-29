"""Integration tests for the headless executable and its embedded examples."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

EXE = Path(sys.argv[1]).resolve()
SKILL = Path(__file__).resolve().with_name("SKILL.md")


def fixture(work):
    # Map RAM at C000. Store a semihost stdin read at C001.
    rom = bytearray.fromhex("3e 20 d3 f3 3e 04 db 10 32 01 c0")
    # Configure PIO port B with UART TX as output.
    rom.extend(bytes.fromhex("3e cf d3 d3 3e ef d3 d3"))
    for byte in b"guestUART":
        for bit in [0] + [(byte >> i) & 1 for i in range(8)] + [1]:
            rom.extend([0x3e, bit << 4, 0xd3, 0xd1])
    rom.extend(bytes.fromhex("3e 2a"))
    writer = len(rom)
    rom.extend(bytes.fromhex("32 00 c0"))
    update = len(rom)
    # NOP (4 T-states), JP _update (10 T-states).
    rom.extend([0, 0xc3, update & 255, update >> 8])
    (work / "boot.img").write_bytes(rom.ljust(16384, b"\0"))
    (work / "boot.map").write_text("_update = $%x ; addr, public\n_state = $c000 ; addr, public\n" % update)
    return writer, update


def check(work):
    writer, update = fixture(work)
    base = [EXE, "--rom", "boot.img", "--map", "boot.map"]

    def run(commands, *options, success=True):
        result = subprocess.run(base + list(options), input=commands, text=True,
                                capture_output=True, timeout=5)
        assert (result.returncode == 0) == success, (commands, options, result)
        return result

    def replies(commands, *options, success=True):
        result = run(commands, "--format=jsonl", *options, success=success)
        rows = [json.loads(line) for line in result.stdout.splitlines()]
        assert [r["seq"] for r in rows] == list(range(1, len(rows)+1))
        return rows

    isolated = run("regs", "--isolated", "--console", "--rtc-start", "946684800")
    assert "HostFS" not in isolated.stdout
    run("", "--rtc-start", "bad", success=False)
    env = dict(os.environ, ZEAL_NATIVE_ROM=str(work / "boot.img"))
    assert subprocess.run([EXE, "--isolated", "--console"], env=env, input=b"", capture_output=True).returncode

    # Mounting the home directory itself must log only its abbreviation.
    home_var = "APPDATA" if os.name == "nt" else "HOME"
    env = dict(os.environ, **{home_var: work.resolve().as_posix()})
    mounted = subprocess.run(base + ["--console", "--hostfs", "."], input=b"quit\n",
                             capture_output=True, env=env, check=True, timeout=5)
    abbreviation = b"%APPDATA%" if os.name == "nt" else b"~"
    assert b"[HostFS] " + abbreviation + b" loaded successfully" in mounted.stdout

    info, pages, instructions = replies("info\nmmu\nu 0 2")
    assert info["data"]["protocol_version"] == 1 and info["data"]["cpu_hz"] == 10000000
    assert pages["data"][0]["virtual"] == 0 and instructions["data"][1]["address"] == 2
    assert replies("until _missing 1")[0]["code"] == "unknown_symbol"

    for fmt in ("text", "jsonl"):
        path = work / ("failure-" + fmt + ".json")
        run("until _update 100000\nexpect mem _state 0", "--format=" + fmt,
            "--failure-report", str(path), success=False)
        report = json.loads(path.read_bytes())
        assert report["command"] == "expect mem _state 0" and report["line"] == 2
        assert report["mismatch"] == dict(address=0xc000, expected=0, actual=42)
        assert report["registers"]["pc"] == update and report["stop_reason"] == "target"
        assert report["mmu"][3]["physical"] == 0x80000 and len(report["trace"]) <= 16

    rows = replies("until _update 100000\nsample _update 3 42\nbp _update\nsample _update 4 30\nbl")
    complete, partial = rows[1], rows[3]
    stamps = complete["data"]["samples"]
    assert complete["ok"] and [b-a for a, b in zip(stamps, stamps[1:])] == [14, 14]
    assert partial["code"] == "budget_exhausted" and len(partial["data"]["samples"]) == 2
    assert rows[-1]["data"] == [update]

    import zlib
    frame = replies("frame 1000000 capture.ppm")[0]["data"]
    payload = (work / "capture.ppm").read_bytes().split(b"\n", 3)[3]
    assert frame["reason"] == "frame" and len(payload) == frame["width"] * frame["height"] * 3
    assert frame["crc32"] == format(zlib.crc32(payload), "08x")
    assert replies("frame 1")[0]["code"] == "budget_exhausted"
    assert replies("bp 2\nframe 1000000")[1]["data"]["reason"] == "breakpoint"

    help_text = subprocess.check_output([EXE, "--help"], stderr=subprocess.STDOUT)
    assert b"--skill" in help_text and b"--mcp" in help_text
    guide = SKILL.parents[2] / "tools/zeal-mcp/README.md"
    assert subprocess.check_output([EXE, "--mcp"]) == guide.read_bytes()
    skill = SKILL.read_text(encoding="utf8")
    assert subprocess.check_output([EXE, "--skill"]) == SKILL.read_bytes()
    # Run the exact command stream and Python example agents receive.
    script = skill.split("<<'COMMANDS'\n", 1)[1].split("\nCOMMANDS", 1)[0]
    run(script, "--console", "--strict")
    fence = chr(96) * 3
    example = skill.split(fence + "python\n", 1)[1].split(fence, 1)[0]
    namespace = {}
    exec(example, namespace)
    assert namespace["update_period"](EXE, work) == 14

    with tempfile.TemporaryFile() as log:
        with subprocess.Popen(base + ["--format=jsonl", "--strict"], stdin=subprocess.PIPE,
                              stdout=subprocess.PIPE, stderr=log, text=True) as proc:
            def request(cmd):
                proc.stdin.write(cmd + "\n")
                proc.stdin.flush()
                row = json.loads(proc.stdout.readline())
                assert row["ok"], row
                return row["data"]

            try:
                request("wp _state w")
                stop = request("run 1000000")
                assert stop["reason"] == "watchpoint" and stop["pc"] == update, stop
                assert stop["watch"] == dict(pc=writer, address=0xc000, value=42, access="write")
                request("wc _state")
                request("expect mem _state 42 255")
                assert request("rb _state 2")["bytes"] == [42, 255]
                request("bp _update")
                assert request("until _update 4294967297")["elapsed_tstates"] == 14
                assert request("bl") == [update]
                assert request("regs")["pc"] == update
                request("quit")
                assert proc.wait(timeout=5) == 0
            finally:
                if proc.poll() is None:
                    proc.kill()
        log.seek(0)
        assert b"guestUART" in log.read()

    rows = replies("# start\n\nuntil bogus 10\nquit\n", "--strict", success=False)
    assert len(rows) == 1 and rows[0]["line"] == 3 and not rows[0]["ok"]
    for opts in [("--rom", "absent.img"), ("--hostfs", "missing-dir"),
                 ("--strict", "--map", "missing.map"), ("--strict", "--brk", "_missing"),
                 ("--headless=bad",), ("--headless", "-1")]:
        run("", *opts, success=False)
    result = run("# comment\ninvalid\nquit", "--format=text", "--strict", success=False)
    assert "line 2:" in result.stderr and "Quit" not in result.stdout
    for cmd in ["run 0", "run -1", "so 0", "bp 0x10000", "expect mem 0 0xff"]:
        assert not replies(cmd, "--strict", success=False)[0]["ok"]
    rows = replies("until _update 1\nbl")
    assert not rows[0]["ok"] and rows[0]["data"]["reason"] == "budget"
    assert rows[0]["data"]["elapsed_tstates"] == 7 and rows[1]["data"] == []
    rows = replies("bp 2\nuntil _update 100\nbl")
    assert not rows[1]["ok"] and rows[1]["data"]["reason"] == "breakpoint"
    assert rows[2]["data"] == [2]
    # A timed-out temporary breakpoint cannot stop a later run.
    rows = replies("until _update 1\nrun 10000")
    assert rows[1]["data"]["reason"] == "budget"
    for bad in ["wb _state " + "1 " * 257, "wb _state 1 bad", "wb _state 1" + " " * 4096]:
        rows = replies("until _update 100000\n" + bad + "\nrb _state 2")
        assert not rows[1]["ok"] and rows[2]["data"]["bytes"] == [42, 255]
    payload = " ".join(str(i) for i in range(256))
    rows = replies(f"until _update 100000\nwb _state {payload}\nrb _state 256", "--strict")
    assert rows[-1]["data"]["bytes"] == list(range(256))
    rows = replies("run 1\nreset\ns")
    assert rows[2]["data"]["tstates"] > rows[0]["data"]["tstates"]
    (work / "boot.img").write_bytes(bytes.fromhex("c3 00 00").ljust(16384, b"\0"))
    rows = replies("run 50\nexpect mem 0 255", "--strict", "--no-reset", success=False)
    assert rows[0]["data"]["reason"] == "exit" and not rows[1]["ok"]
    # A CALL that never returns. The bounded step-over must release its breakpoint.
    (work / "boot.img").write_bytes(bytes.fromhex("cd 06 00 00 00 00 c3 06 00").ljust(16384, b"\0"))
    rows = replies("so 25\ntrace 2\nstack\nbl")
    assert not rows[0]["ok"] and rows[0]["data"]["reason"] == "budget"
    if rows[1]["ok"]:  # Trace recording can be compiled out.
        assert rows[1]["data"][-1]["pc"] == 6
        assert rows[1]["data"][-1]["bytes"] == [0xc3, 6, 0]
        assert rows[2]["data"]["frames"][-1]["target"] == 6
    else:
        assert not rows[2]["ok"] and "unavailable" in rows[1]["error"]
    assert rows[3]["data"] == []


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as directory:
        original = Path.cwd()
        os.chdir(directory)
        try:
            for name in ("HOME", "USERPROFILE", "APPDATA"):
                os.environ[name] = directory
            for media in ("ROM", "EEPROM", "TF"):
                os.environ.pop("ZEAL_NATIVE_" + media, None)
            check(Path(directory))
        finally:
            os.chdir(original)
