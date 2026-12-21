"""Record v1 #2128's tool listing, submit receipts and health lines.

Use Python -I with the pinned checkout's drivers/rpc and the output path.
Workers are scripted by generate_v1.py. No harness or network is involved.
"""
import asyncio
import json
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
import generate_v1 as fixture  # noqa: E402


async def record(tasks, ceiling):
    worker = fixture.Scripted()
    runner = fixture.grok_batch.GrokBatchRunner(max_subagents=ceiling, executor=worker, clock=fixture.FakeClock())
    try:
        reply = await runner.handle_tool({"action": "submit", "tasks": tasks})
        assert not reply["isError"]
        await fixture.drain()
        assert len(worker.started) == ceiling
        result = {"text": reply["content"][0]["text"], "health": runner.state.health_line()}
        worker.future(worker.started[0]).set_result("done")
        await fixture.drain()
        assert len(worker.started) == ceiling + 1
        result["refilled"] = runner.state.health_line()
        return result
    finally:
        await runner.stop()
        await fixture.drain()


async def main():
    old = json.loads(Path(__file__).with_name("cases.json").read_text())
    boundary = old["scenarios"][0]["steps"][4]["args"]["tasks"]
    assert len(boundary) == 257
    large = [{"id": f"t{i}", "prompt": f"work {i}"} for i in range(1, 1501)]
    current = {
        "commit": "73f5e722be593105b259122f5c041f9faf5f77de",
        "tool": fixture.grok_batch.tool_spec(),
        "boundary": await record(boundary, old["rig"]["ceiling"]),
        "large": await record(large, 1024),
    }
    fixture.OUT.write_text(json.dumps(current, indent=2, ensure_ascii=False) + "\n")


if __name__ == "__main__":
    asyncio.run(main())
