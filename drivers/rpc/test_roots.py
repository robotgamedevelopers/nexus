"""The root rule (nexus_rpc/roots.py) against the shared corpus, tests/wall/root-commands.txt, which the Claude
driver's hook and nexus_sandbox answer too: every case answered, by spelling alone (no path is looked up on disk).
Then project_shell's refusal before anything runs, and the caches every walled AI's tools use."""
import asyncio
import unittest
from pathlib import Path
from unittest import mock

from nexus_rpc import project_tools, roots
from nexus_rpc.account_runtime import cache_env, process_env

HOME = "/home/person"
AI = f"{HOME}/NexusWorkspaces/ai"
CORPUS = Path(__file__).resolve().parents[2] / "tests/wall/root-commands.txt"


def no_disk(_path):
    return None


def corpus():
    cases = []
    for number, row in enumerate(CORPUS.read_text().split("\n"), 1):
        if row == "" or row.startswith("#"):
            continue
        verdict, cwd, command = row.split("\t", 2)
        cwd = AI if cwd == "AI" else f"{AI}/work/bench" if cwd == "SUB" else cwd
        cases.append((number, verdict, cwd, command))
    return cases


class Corpus(unittest.TestCase):
    def test_every_case_is_answered_as_it_says(self):
        cases = corpus()
        self.assertGreaterEqual(len(cases), 60, "the corpus is read whole")
        for number, verdict, cwd, command in cases:
            with self.subTest(line=number, command=command):
                self.assertIn(verdict, ("refuse", "allow"))
                why = roots.refusal(command, cwd, AI, HOME, no_disk)
                if verdict == "refuse":
                    self.assertIsNotNone(why)
                    self.assertTrue(why.startswith(roots.RULE))
                else:
                    self.assertIsNone(why)

    def test_the_firmlink_and_links_are_resolved_before_deciding(self):
        links = {f"{AI}/up": "/", f"{AI}/data": f"/System/Volumes/Data{HOME}"}
        self.assertIsNotNone(roots.refusal("ls up", AI, AI, HOME, links.get))
        self.assertIsNotNone(roots.refusal("find data -name x", AI, AI, HOME, links.get))
        self.assertIsNone(roots.refusal("ls src", AI, AI, HOME, links.get))

    def test_a_here_document_body_is_data_and_quotes_keep_a_word_whole(self):
        self.assertEqual(roots.simple_commands("cat <<'EOF' > f\nfind / -name x\nEOF\nls"), [["cat", ">", "f"], ["ls"]])
        self.assertEqual(roots.simple_commands('echo "a / b" && ls /tmp'), [["echo", "a / b"], ["ls", "/tmp"]])

    def test_the_rule_is_the_claude_drivers_word_for_word(self):
        text = (Path(__file__).resolve().parents[1] / "claude/src/roots.ts").read_text()
        at = text.index("export const kRootRuleText = ")
        body = text[at:text.index(";\n", at)]
        words = "".join(part.split("'")[1] for part in body.split("\n"))
        self.assertEqual(words, roots.RULE)


class Shell(unittest.TestCase):
    def test_a_root_command_is_refused_before_anything_runs(self):
        with mock.patch.object(project_tools.asyncio, "create_subprocess_exec") as run, \
                mock.patch.dict(project_tools.os.environ, {"HOME": HOME}):
            result = asyncio.run(project_tools.shell("/wall", AI, "/scratch", "find / -name tla2tools.jar"))
            run.assert_not_called()
        self.assertTrue(result["isError"])
        self.assertTrue(result["content"][0]["text"].startswith(roots.RULE))


class Caches(unittest.TestCase):
    def test_the_temporary_directory_and_caches_are_the_ais_own(self):
        self.assertEqual(cache_env("/t/ai"), {
            "TMPDIR": "/t/ai", "TMPPREFIX": "/t/ai/zsh", "PYTHONPYCACHEPREFIX": "/t/ai/pycache",
            "XDG_CACHE_HOME": "/t/ai/cache", "GOCACHE": "/t/ai/go-build", "npm_config_cache": "/t/ai/npm"})
        kept = cache_env("/t/ai", {"GOCACHE": "/g", "npm_config_cache": "/n"})
        self.assertNotIn("GOCACHE", kept)
        self.assertNotIn("npm_config_cache", kept)

    def test_a_harness_with_its_own_temporary_directory_keeps_its_caches_there(self):
        env = process_env("grok", Path("/h"))
        self.assertEqual(env["PYTHONPYCACHEPREFIX"], "/h/.grok/tmp/pycache")
        self.assertEqual(env["GOCACHE"], "/h/.grok/tmp/go-build")
        self.assertEqual(env["XDG_CACHE_HOME"], "/h/.cache")

    def test_project_shell_passes_the_caches_into_the_wall(self):
        argv, env = project_tools.shell_command("/wall", "/root", "/scratch", "pwd")
        self.assertEqual(env["PYTHONPYCACHEPREFIX"], "/scratch/pycache")
        for name in ("TMPDIR", "PYTHONPYCACHEPREFIX", "XDG_CACHE_HOME", "GOCACHE", "npm_config_cache"):
            self.assertIn(name, argv[argv.index("--env", 0):])



class HardenedBypasses(unittest.TestCase):
    def test_hardened_bypasses_are_refused(self):
        bypasses = [
            ("commented_heredoc", "# <<EOF\nfind / -name secret"),
            ("escaped_dquote_desync", 'echo "\\""; find /'),
            ("env_mdfind", "env mdfind foo"),
            ("env_prefix_mdfind", "FOO=1 mdfind foo"),
            ("command_mdfind", "command mdfind foo"),
            ("exec_mdfind", "exec mdfind foo"),
            ("backtick_ls_root", "echo `ls /`"),
            ("nested_sh_c", "sh -c 'find /'"),
            ("nested_bash_e_c", "bash -e -c 'find /'"),
            ("grep_attached_f", "grep -rn -f/dev/null /"),
            ("rg_long_regexp", "rg --regexp=secret /Users"),
            ("grep_attached_e", "grep -efoo /"),
            ("tilde_user", "ls ~glenn"),
            ("param_home_trim", "ls ${HOME%/}"),
            ("brace_expansion", "ls /{Users,Library}"),
            ("nul_byte", "ls /\x00"),
        ]
        for name, cmd in bypasses:
            with self.subTest(name=name, cmd=cmd):
                why = roots.refusal(cmd, AI, AI, HOME, no_disk)
                self.assertIsNotNone(why, f"{name} ({cmd!r}) must be refused")


if __name__ == "__main__":
    unittest.main()
