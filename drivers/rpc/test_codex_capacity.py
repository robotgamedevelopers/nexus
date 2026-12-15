"""Account-level reservations use the kernel lifetime of paid Codex hosts."""
import asyncio
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

from nexus_rpc.codex_capacity import registered_root, reserve


class Capacity(unittest.IsolatedAsyncioTestCase):
    async def test_roots_and_children_share_one_queue(self):
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            with registered_root(d), registered_root(d):
                first, second = reserve(d, 32, 1025), reserve(d, 32, 1025)
                _, a = await first.__aenter__()
                _, b = await second.__aenter__()
                self.assertEqual((a, b), (16, 16))
                queued = reserve(d, 32, 3)
                waiting = asyncio.create_task(queued.__aenter__())
                await asyncio.sleep(0.03)
                self.assertFalse(waiting.done())
                await first.__aexit__(None, None, None)
                self.assertEqual((await asyncio.wait_for(waiting, 2))[1], 3)
                await queued.__aexit__(None, None, None)
                await second.__aexit__(None, None, None)
            self.assertEqual(list(d.glob('ticket-*')), [])
            self.assertEqual(list(d.glob('root-*')), [])

    async def test_host_outlives_owner_and_waiter_can_cancel(self):
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            async with reserve(d, 2, 2) as (fd, _):
                host = subprocess.Popen([sys.executable, '-c', 'import sys;sys.stdin.read()'],
                                        stdin=subprocess.PIPE, pass_fds=(fd,))
            try:
                queued = reserve(d, 2, 2)
                task = asyncio.create_task(queued.__aenter__())
                await asyncio.sleep(0.03)
                self.assertFalse(task.done())
                task.cancel()
                with self.assertRaises(asyncio.CancelledError):
                    await task
                self.assertEqual(len(list(d.glob('ticket-*'))), 1)
            finally:
                host.communicate(timeout=5)
            async with reserve(d, 2, 2) as (_, width):
                self.assertEqual(width, 2)
