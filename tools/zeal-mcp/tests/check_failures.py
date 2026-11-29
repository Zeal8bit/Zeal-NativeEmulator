"""Protocol and lifecycle faults with real child processes on the host platform."""
import asyncio
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

from zeal_mcp.session import Session, validate_command


CHILD = """
import json, sys, time
for seq, command in enumerate(sys.stdin, 1):
    cmd = command.strip()
    if cmd == 'stall':
        sys.stderr.buffer.write(b'x' * 200000 + b'UART tail')
        sys.stderr.flush()
        time.sleep(60)
    if cmd == 'bad':
        print('broken JSON', flush=True)
        continue
    data = {'protocol_version': int(sys.argv[1])} if cmd == 'info' else None
    print(json.dumps({'seq': 111 if cmd == 'wrong_seq' else seq, 'data': data, 'ok': True}), flush=True)
"""


class FaultTests(unittest.IsolatedAsyncioTestCase):
    async def asyncSetUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.rom = self.root / "test.rom"
        self.rom.write_bytes(b"rom")

    async def launch(self, version=1):
        session = Session(sys.executable, 3, self.root)
        self.addAsyncCleanup(session.finish, "test cleanup")
        spawn = asyncio.create_subprocess_exec

        async def child(*args, **kwargs):
            return await spawn(sys.executable, "-u", "-c", CHILD, str(version), **kwargs)

        with patch("asyncio.create_subprocess_exec", child):
            await session.launch({"rom": self.rom}, None, None)
        return session

    async def test_incompatible(self):
        with self.assertRaisesRegex(ValueError, "version 1"):
            await self.launch(version=2)

    async def test_deadline_and_diagnostics(self):
        session = await self.launch()
        session.timeout = .3
        result = await session.execute(["first", "stall", "later"])
        self.assertEqual(result["error"], "Host deadline expired")
        self.assertEqual(result["skipped"], ["later"])
        self.assertEqual(result["results"][0]["command"], "first")
        self.assertTrue(session.ended)
        self.assertIsNotNone(session.proc.returncode)
        summary = session.summary()
        self.assertEqual(summary["unknown_outcome"], "stall")
        self.assertEqual(summary["last_confirmed"], "first")
        self.assertTrue(summary["stderr_tail"].endswith("UART tail"))
        self.assertLessEqual(len(summary["stderr_tail"]), 16384)
        self.assertNotIn("stall", session.replay.read_text())

    async def test_cancel_inflight_and_queued(self):
        session = await self.launch()
        running = asyncio.create_task(session.execute(["stall"]))
        async with asyncio.timeout(2):
            while not session.tail.endswith(b"UART tail"):
                await asyncio.sleep(.01)
        queued = asyncio.create_task(session.execute(["later"]))
        await asyncio.sleep(0)
        queued.cancel()
        with self.assertRaises(asyncio.CancelledError):
            await queued
        self.assertFalse(session.ended)
        running.cancel()
        with self.assertRaises(asyncio.CancelledError):
            await running
        self.assertIsNotNone(session.proc.returncode)
        self.assertEqual(session.inflight, "stall")

    async def test_protocol_loss(self):
        for command in ["bad", "wrong_seq"]:
            session = await self.launch()
            result = await session.execute(["first", command, "later"])
            self.assertFalse(result["available"])
            self.assertEqual(result["unknown_outcome"], command)
            self.assertEqual(result["last_confirmed"], "first")
            self.assertEqual(result["skipped"], ["later"])
            self.assertIsNotNone(session.proc.returncode)

    def test_validate_before_dispatch(self):
        for command in ["", " # comment", "regs\nquit", "continue", "so", "step_over",
                        "frame 50 ../a.ppm", "screenshot /outside.ppm", "screenshot a.ppm\vbad"]:
            with self.assertRaises(ValueError, msg=command):
                validate_command(command)


if __name__ == "__main__":
    unittest.main()
