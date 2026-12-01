"""Run from each staged RPC environment with the bundle path as argv[1]."""
import asyncio
import json
from pathlib import Path
import sys
import tempfile

from nexus_rpc.project_tools import project_tools
import nexus_rpc


async def check(tree):
    assert Path(nexus_rpc.__file__).resolve().is_relative_to((tree / "drivers").resolve())
    helper = tree / "bin"
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        grants = root / "tool-grants"
        async def status(args):
            assert args == {"action":"pending"}
            return {"content":[{"type":"text","text":"Waiting 0"}]}
        async with project_tools(root, None, [], query_bus=status, toolkit_path=str(helper / "nexus-tools"),
                                 fleet_config=(str(helper / "nexus-config"), str(root / "fleet-config"), "fixture"),
                                 vault=(str(helper / "nexus-secrets"), str(root / "vault/fixture/first")),
                                 cairn=(str(helper / "nexus-cairn"), str(root / "notes/1")),
                                 reserve=(str(helper / "nexus-reserve"), str(root / "reserve/1"), "fixture")) as (_, socket):
            reader, writer = await asyncio.open_unix_connection(str(socket))
            async def rpc(method, params):
                writer.write(json.dumps({"jsonrpc":"2.0","id":1,"method":method,"params":params}).encode()+b"\n")
                await writer.drain()
                return json.loads(await asyncio.wait_for(reader.readline(), 20))["result"]

            async def call(tool_name, **args):
                return await rpc("tools/call", {"name":tool_name, "arguments":args})

            try:
                names = {tool["name"] for tool in (await rpc("tools/list", {}))["tools"]}
                assert (await call("nexus_bus_status", action="pending"))["content"][0]["text"] == "Waiting 0"
                assert not (await call("nexus_config", action="machine list")).get("isError")
                assert (await call("nexus_config", action="machine add", name="bench", fields={"user":"tester"}))["isError"]
                assert (await call("nexus_secrets", action="names"))["content"][0]["text"].startswith("None. The vault this session reads, AI fixture on account first ")
                assert (await call("nexus_secrets", action="init"))["isError"]
                assert (await call("nexus_secrets", action="show", name="EXAMPLE"))["isError"]
                assert {"nexus_secrets", "nexus_tools", "nexus_cairn", "nexus_reserve"} <= names
                assert "tasks:" in (await call("nexus_tools", action="plan", tool="fleet", name="prompt"))["content"][0]["text"]
                up = (await call("nexus_tools", action="catalog", tool="fleet", name="up"))["content"][0]["text"]
                assert "nexus_fleet up" in up
                stats = await call("nexus_cairn", action="stats", files={"note.md":"# Workshop\nAmber lantern lights the workbench."})
                assert not stats.get("isError"), stats
                assert (await call("nexus_reserve", action="set", slots=3))["isError"]
                grants.touch(mode=0o600)
                grants.write_text("another reserve.set\n")
                assert (await call("nexus_reserve", action="set", slots=3))["isError"]
                grants.write_text("fixture reserve.set\n")
                changed = await call("nexus_reserve", action="set", slots=3)
                assert not changed.get("isError"), changed
                grants.unlink()
                assert (await call("nexus_reserve", action="set", slots=1))["isError"]
                assert json.loads((await call("nexus_reserve", action="status"))["content"][0]["text"])["capacity"] == 3
            finally:
                writer.close()
                await writer.wait_closed()


asyncio.run(check(Path(sys.argv[1]).resolve()))
print("Installed RPC catalog, Cairn and live capability grant/revocation passed.")
