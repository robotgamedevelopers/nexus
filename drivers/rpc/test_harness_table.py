"""Pin the choices and ACP wire behavior from the branch-based driver in db87c4c8."""

from types import SimpleNamespace
import unittest
from unittest.mock import AsyncMock, Mock, patch

from nexus_rpc import backends, driver


class HarnessTable(unittest.TestCase):
    def test_pre_table_dispatch(self):
        self.assertEqual(driver.NAMES, dict(codex="Codex", antigravity="Antigravity", grok="Grok", muse="Muse"))
        self.assertEqual(driver.STEERS, set(driver.NAMES))
        self.assertEqual(driver.PROJECT_HARNESSES, {"antigravity", "grok", "muse"})
        self.assertEqual(driver.QUEUES, {"antigravity"})
        self.assertEqual(driver.PARKS, {"antigravity"})
        self.assertEqual(driver.RELOAD_NOTICE, {"antigravity"})
        self.assertEqual(set(driver.IDLE), {"codex", "grok", "muse"})
        for key in driver.NAMES:
            with self.subTest(ai=key):
                adapter = "acp" if key in {"antigravity", "grok"} else key
                self.assertIs(driver.BACKENDS[key], getattr(backends, adapter))
                self.assertIs(driver.PROMPTS[key], getattr(backends, adapter + "_prompt"))
                self.assertIs(driver.RESET_QUERIES[key], getattr(backends, key + "_reset_query"))
                if key in driver.IDLE:
                    self.assertIs(driver.IDLE[key], getattr(backends, key + "_idle"))
                for project in (False, True):
                    self.assertEqual(driver.broker_binding(key, project, "ai", ".", None) is not None,
                                     project or key == "codex")

    def test_pre_table_launch_choices(self):
        for key, row in backends.HARNESSES.items():
            with self.subTest(ai=key):
                self.assertEqual(row.native_shell, key == "codex")
                self.assertEqual(row.native_goal, key == "codex")
                self.assertEqual(row.account_capacity, key == "codex")
                self.assertEqual(row.worker_context, key == "antigravity")
                self.assertEqual(row.search_tools, key == "grok")
                self.assertEqual(row.classify_prompt_refusal, key == "grok")
                self.assertEqual(row.audit_version, key == "grok")
                self.assertEqual(row.agent_env, ("GROK_AGENT", "nexus-conversation") if key == "grok" else None)
                self.assertEqual(row.no_memory_env, ("GROK_MEMORY", "0") if key == "grok" else None)
                self.assertEqual(row.subagent_instructions, key == "muse")
                self.assertEqual(row.settle_on_resume, key == "muse")
                self.assertEqual(row.reconnect_tools, key == "muse")
                for options in (False, True):
                    self.assertEqual(row.private_room or (row.worker_context and not options),
                                     key in {"grok", "muse"} or (key == "antigravity" and not options))


class AcpWire(unittest.IsolatedAsyncioTestCase):
    async def test_first_prompt_and_steer(self):
        for key in ("grok", "antigravity"):
            with self.subTest(ai=key):
                calls = []
                turn = SimpleNamespace(
                    harness=key, sid="session", prompt="hi", args=SimpleNamespace(cwd="."),
                    instructions="standing", instructions_owed=True, adopt=None, agents=None,
                    caps={}, wake=False, model="", effort="", session_model="", session_effort="",
                    steered_end=AsyncMock(), tokens=Mock(), current_meter=Mock(), emit_meter=Mock(),
                    steering=lambda rpc, method, params: calls.append((method, params("more"))),
                )

                async def call(method, params, handle, **kw):
                    calls.append((method, params))
                    kw["written"]()
                    return {"stopReason": "end_turn", "_meta": {"usage": {"inputTokens": 13}},
                            "usage": {"inputTokens": 27}}

                with patch.object(backends, "uuid7", return_value="id"), \
                        patch.object(backends, "antigravity_quota", AsyncMock()):
                    await backends.acp_prompt(SimpleNamespace(call=call), turn)
                self.assertEqual(len(calls), 2)
                self.assertEqual(calls[0][0], "session/prompt")
                self.assertEqual(calls[0][1]["prompt"][-1], {"type": "text", "text": "hi"})
                if key == "grok":
                    self.assertEqual(calls[0][1]["prompt"][0]["resource"]["text"], "standing")
                    self.assertEqual(calls[1], ("_x.ai/interject", {
                        "sessionId": "session", "interjectionId": "id", "text": "more"}))
                    self.assertEqual(turn.tokens.call_args.args[0], 13)
                else:
                    self.assertEqual(len(calls[0][1]["prompt"]), 1)
                    self.assertEqual(calls[1], ("session/prompt", {
                        "sessionId": "session", "prompt": [{"type": "text", "text": "more"}]}))
                    self.assertEqual(turn.tokens.call_args.args[0], 27)

    async def test_open_and_resume(self):
        for key in ("grok", "antigravity"):
            for resume in (None, "prior"):
                with self.subTest(ai=key, resume=resume):
                    calls = []
                    caps = {"_meta": {"antigravity": {"systemPrompt": {"append": True}}},
                            "promptCapabilities": {"embeddedContext": True}}

                    async def call(method, params, **kw):
                        calls.append((method, params))
                        if method == "initialize":
                            return {"agentCapabilities": caps, "authMethods": [{"id": "cached_token"}]}
                        if method in ("session/new", "session/load"):
                            return {"sessionId": resume or "fresh",
                                    "_meta": {"antigravity": {"tier": {"name": "Google AI Pro"}}}}
                        if method == "_x.ai/billing":
                            return {"subscription_tier": "supergrok"}
                        self.assertEqual(method, "authenticate")
                        return {}

                    rpc = SimpleNamespace(call=call, events=[])
                    turn = SimpleNamespace(
                        harness=key, cwd=".", resume=resume, missing=Mock(), model="", effort="",
                        account="fixture", account_home=None, current_meter=Mock(), session=lambda sid: sid,
                        instructions="standing", credential=Mock(), args=SimpleNamespace(),
                    )
                    with patch.object(backends, "generation", return_value=1), \
                            patch.object(backends.time, "time", return_value=7), \
                            patch.object(backends, "session_catalog", AsyncMock(return_value="")), \
                            patch.object(backends, "account_efforts", AsyncMock(return_value=({}, []))) as efforts, \
                            patch.object(backends, "acp_prompt", AsyncMock()):
                        await backends.acp(rpc, turn)
                    open_method = "session/load" if resume else "session/new"
                    expected = ["initialize", open_method]
                    options = {"cwd": ".", "mcpServers": []}
                    if resume:
                        options["sessionId"] = resume
                    if key == "grok":
                        expected = ["initialize", "authenticate", open_method, "_x.ai/billing"]
                        self.assertIsInstance(turn.agents, backends.GrokAgents)
                        efforts.assert_not_awaited()
                    else:
                        options["_meta"] = {"antigravity": {"systemPrompt": {"append": "standing"}}}
                        self.assertIsInstance(turn.agents, backends.AntigravityAgents)
                        efforts.assert_awaited_once()
                    self.assertEqual([method for method, _ in calls], expected)
                    self.assertEqual(dict(calls)[open_method], options)
                    self.assertEqual(turn.instructions_owed, not resume)
