"""Every tool schema nexus advertises must build in every harness. Antigravity validates each schema against the JSON
Schema metaschema and compiles every `pattern` with Go's regexp (RE2); one pattern RE2 refuses and the AI's whole toolbox
fails to build, so the AI cannot run at all (Emma, 2026-12-01: a lookahead in nexus_sprint's action). RE2 has no
lookaround, no backreference, no atomic group and no possessive quantifier; this test refuses each in any pattern of any
listed tool, with every binding on."""
import re
import unittest

from nexus_rpc import project_tools

NOT_RE2 = (
    (r"\(\?[=!]", "lookahead"),
    (r"\(\?<[=!]", "lookbehind"),
    (r"\(\?>", "atomic group"),
    (r"(?<!\\)(?:\\\\)*\\[1-9]", "backreference"),
    (r"(?<!\\)[*+?}]\+", "possessive quantifier"),
)


def patterns(node, path=""):
    if isinstance(node, dict):
        for key, value in node.items():
            if key in ("pattern",) and isinstance(value, str):
                yield path + "/pattern", value
            elif key == "patternProperties" and isinstance(value, dict):
                for name, sub in value.items():
                    yield path + "/patternProperties", name
                    yield from patterns(sub, path + "/patternProperties/" + name)
            else:
                yield from patterns(value, path + "/" + key)
    elif isinstance(node, list):
        for index, value in enumerate(node):
            yield from patterns(value, f"{path}/{index}")


def refused(pattern):
    return [name for regex, name in NOT_RE2 if re.search(regex, pattern)]


class PortableSchemas(unittest.TestCase):
    def listed(self):
        on = "/x"
        return project_tools.listed_tools(shell=True, broker=on, toolkit_path=on, reserve=on, fleet_config=on, sprint=on,
                                          vault=on, cairn=on, roadmap=on, nova=on, sandbox=on, query_bus=True,
                                          native_send=True, source={"source": on}, house=True, ui=True, version=True,
                                          discord=True, bsky=True, mail=True) + \
            project_tools.listed_tools(sender="ada")

    def test_no_listed_tool_has_a_pattern_go_regexp_refuses(self):
        tools = self.listed()
        self.assertGreater(len(tools), 10)
        seen = 0
        for tool in tools:
            for where, pattern in patterns(tool.get("inputSchema", {})):
                seen += 1
                self.assertEqual(refused(pattern), [], f"{tool['name']}{where}: {pattern}")
                re.compile(pattern)
        self.assertGreater(seen, 0)

    def test_the_check_refuses_each_construct(self):
        self.assertEqual(refused(r"^(?!(?:run|worker|dash)(?: |$))[a-z]+$"), ["lookahead"])
        self.assertEqual(refused(r"(?<=a)b"), ["lookbehind"])
        self.assertEqual(refused(r"(?>a+)b"), ["atomic group"])
        self.assertEqual(refused(r"(a)\1"), ["backreference"])
        self.assertEqual(refused(r"a++b"), ["possessive quantifier"])
        self.assertEqual(refused(r"^(?:nx-[1-9][0-9]*-[0-9a-f]{32}|\\1|a\+)$"), [])


if __name__ == "__main__":
    unittest.main()
