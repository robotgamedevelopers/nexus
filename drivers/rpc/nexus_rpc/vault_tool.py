"""Account-bound encrypted vault operations, and nova-secrets exec of the server login's store."""
import asyncio
from . import served
from .tool_helper import call as call_helper

NAME = "nexus_secrets"
TOOL = served.tool(NAME)

def call(context, arguments):
    helper, *binding = context
    return call_helper(helper, arguments, *binding, tool=NAME)

async def acall(context, arguments, *, set_vault=None):
    if isinstance(arguments, dict) and arguments.get("action") == "set" and set_vault is not None:
        unknown = sorted(set(arguments) - set(TOOL["inputSchema"]["properties"]))
        if unknown:
            return {"content": [{"type": "text", "text": f"refused: malformed (unknown field {unknown[0]})"}], "isError": False}
        return await set_vault(arguments)
    return await asyncio.to_thread(call, context, arguments)
