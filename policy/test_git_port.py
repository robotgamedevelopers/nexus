"""Launcher routing outputs captured from nexus_policy.py at db87c4c8, with synthetic profiles."""
import unittest

import nexus_policy as policy


def host(alias, repos):
    return {"user": "git", "port": 22, "host_key": "forge", "aliases": {"ai": alias}, "repos": {"ai": repos}}


class GitPolicyPort(unittest.TestCase):
    def test_home_precedes_sorted_extra_routes_and_flags_keep_their_bytes(self):
        config = {"git_hosts": {"z.example": host("z-ai", ["Org/R", "Org/X"]), "a.example": host("a-ai", ["team/*"])}}
        expected = [
            '{"alias":"z-ai","host":"z.example","host_key":"forge","port":22,"repository":"Org/Home","user":"git"}',
            '{"alias":"a-ai","host":"a.example","host_key":"forge","port":22,"repositories":["team/*"],"user":"git"}',
            '{"alias":"z-ai","host":"z.example","host_key":"forge","port":22,"repositories":["Org/R","Org/X"],"user":"git"}',
        ]
        self.assertEqual(policy.git_host_flags(config, "ai", "ssh://git@z.example:22/Org/Home.git/"), (expected, []))
        self.assertEqual(policy.git_host_flags(config, "ai", "https://github.com/Org/Home"), (expected[1:], []))

    def test_malformed_list_costs_every_route_and_reports_the_first_bad_pattern(self):
        config = {"git_hosts": {"z.example": host("z-ai", ["Org/R", "Org/R", "Org/O'Neil"]),
                                "a.example": host("a-ai", ["team/*"])}}
        reason = ('config.json: git_hosts.z.example.repos.ai: "Org/O\'Neil" is not "owner/name" or "owner/*" '
                  "(letters, digits, '.', '_' and '-'; no '..', no .git at the end)")
        self.assertEqual(policy.git_hosts(config), (None, reason))
        self.assertEqual(policy.git_host_flags(config, "ai", "a.example:team/name"),
                         ([], ["no git grant for ai's home: " + reason, "no extra git route for ai: " + reason]))

    def test_missing_alias_reports_both_routes_separately(self):
        row = host("z-ai", ["Org/R"])
        row["aliases"] = {"other": "other-alias"}
        problem = ('ai has no ssh alias of its own for z.example: add "ai": "<alias>" to '
                   "git_hosts.z.example.aliases in the server profile's config.json")
        self.assertEqual(policy.git_host_flags({"git_hosts": {"z.example": row}}, "ai", "z.example:Org/R"), ([], [
            "no git grant for ai's home: " + problem + " (an alias whose key is that AI's alone; never the "
            "person's login, never another AI's)",
            "no extra git route for ai: " + problem + ", or take ai out of git_hosts.z.example.repos",
        ]))

    def test_count_and_spelling_boundaries(self):
        patterns = ["org/r" + str(i) for i in range(256)]
        config = {"git_hosts": {"z.example": host("z-ai", patterns)}}
        self.assertEqual(policy.git_extra_routes(config, "ai")[0][0]["repositories"], patterns)
        patterns.append("org/other")
        self.assertEqual(policy.git_extra_routes(config, "ai"), ([], [
            'config.json: git_hosts.z.example.repos.ai must be a list of 1 to 256 repositories, each "owner/name" or "owner/*"'
        ]))
        for size, accepted in ((253, True), (254, False)):
            self.assertEqual(policy.is_git_host("x" * size), accepted)
        for size, accepted in ((510, True), (511, False)):
            self.assertEqual(policy.is_git_repo_pattern("x/" + "n" * size), accepted)
        for port in (True, 1.5, "22", 0, 65536):
            row = dict(host("z-ai", ["org/*"]), port=port)
            self.assertEqual(policy.git_hosts({"git_hosts": {"z.example": row}}),
                             (None, "config.json: git_hosts.z.example.port must be the host's ssh port, "
                              "a whole number from 1 to 65535"))


if __name__ == "__main__":
    unittest.main()
