"""Exercise all public tools across a real stdio MCP connection."""
import argparse
import asyncio
import json
import runpy
import tempfile
from pathlib import Path

from mcp import ClientSession, StdioServerParameters
from mcp.client.stdio import stdio_client

ROOT = Path(__file__).resolve().parents[3]


async def check(args):
    parent = Path(args.fixture_parent).resolve()
    parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=parent) as tmp:
        work = Path(tmp)
        guest = Path(args.server_parent) / work.name if args.server_parent else work
        writer, update = runpy.run_path(str(ROOT / "frontend/headless/test_console.py"))["fixture"](work)
        command, *argv = args.server
        params = StdioServerParameters(command=command, args=argv)
        async with stdio_client(params) as (read, write), ClientSession(read, write) as client:
            await client.initialize()
            names = {t.name for t in (await client.list_tools()).tools}
            assert names == {"start_session", "run_until", "advance", "inspect_state", "read_memory",
                             "watch_memory", "sample_checkpoint", "capture_frame", "send_key", "execute",
                             "close_session"}, names

            async def call(name, **values):
                reply = await client.call_tool(name, values)
                assert not reply.isError, (name, reply.content)
                return json.loads(reply.content[0].text)

            inputs = dict(rom=str(guest / "boot.img"), symbol_map=str(guest / "boot.map"),
                          artifact_dir=str(guest / "artifacts"), rtc_start=946684800)
            bad = await client.call_tool("start_session", dict(inputs, rom=str(guest / "missing")))
            assert bad.isError
            first, second = await asyncio.gather(call("start_session", **inputs), call("start_session", **inputs))
            sid = first["session_id"]
            assert first["info"]["protocol_version"] == 1 and second["session_id"] != sid
            a = dict(session_id=sid)
            await call("watch_memory", **a, address="_state", action="set")
            stop = await call("advance", **a, mode="run", max_tstates=100000)
            watch = stop["data"]["watch"]
            assert watch == dict(pc=writer, address=0xc000, value=42, access="write"), watch
            await call("watch_memory", **a, address="_state", action="clear")
            missed = await call("run_until", **a, target=1, max_tstates=1)
            assert missed["available"] and missed["code"] == "budget_exhausted"
            state, memory = await asyncio.gather(
                call("inspect_state", **a, views=["registers", "mmu", "trace", "stack", "disassembly"],
                     instruction_count=2), call("read_memory", **a, address="_state"))
            assert state["ok"] and memory["data"]["bytes"] == [42]
            views = state["views"]
            assert len(views["disassembly"]["data"]) == 2
            assert views["disassembly"]["data"][0]["address"] == views["registers"]["data"]["pc"]
            target = await call("run_until", **a, target="_update", max_tstates=100)
            assert target["data"]["pc"] == update
            sample = await call("sample_checkpoint", **a, target="_update", hits=4, max_tstates=30)
            assert sample["code"] == "budget_exhausted" and len(sample["data"]["samples"]) == 2
            await call("send_key", **a, key="ENTER", action="tap")
            frame = await call("capture_frame", **a, max_tstates=1000000, filename="frame.ppm")
            assert frame["data"]["reason"] == "frame"
            batch = await call("execute", **a, commands=["expect mem _state 0", "s"])
            assert batch["skipped"] == ["s"] and batch["available"]
            isolated = await call("inspect_state", session_id=second["session_id"], views=["registers"])
            assert isolated["views"]["registers"]["data"]["pc"] == 0
            summary = await call("close_session", **a)
            local = work / "artifacts" / sid
            assert (local / "frame.ppm").stat().st_size > 1000
            assert Path(summary["replay"]).name == "commands.txt"
            commands = (local / "commands.txt").read_text().splitlines()
            replay = await call("execute", session_id=second["session_id"], commands=commands[:commands.index("run 100000")+1])
            assert replay["results"][-1]["reply"]["data"]["watch"] == watch
            # Leave session two open to exercise disconnect cleanup.
        log = work / "artifacts" / second["session_id"] / "transcript.jsonl"
        for _ in range(50):
            if json.loads(log.read_text().splitlines()[-1])["event"] == "end":
                break
            await asyncio.sleep(.1)
        assert json.loads(log.read_text().splitlines()[-1])["event"] == "end", log
        print("PASS: 11 tools, writer PC, budget miss, grouped inspection, isolation, concurrent calls, "
              "sampling, frame artifact, replay and disconnect cleanup")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--fixture-parent", default=tempfile.gettempdir())
    parser.add_argument("--server-parent", help="Container path corresponding to fixture-parent")
    parser.add_argument("server", nargs="+", help="Launch command and arguments after --")
    asyncio.run(check(parser.parse_args()))
