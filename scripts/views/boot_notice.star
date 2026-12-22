"""What the person is told when the server starts on other scripts than the ones on disk (roadmap 3.4).

The server calls this on the bundle it started on: the last good scripts it kept, or, with none it can use, the
scripts this release ships built into the server. Either compiled and passed its checks, so it can say this while the
scripts on disk cannot. fact is {"from": "kept" or "packaged", "disk_error": the first line of why the scripts on disk
were refused, "kept_error": why no kept bundle could be used (with "packaged"), "sha256": the bundle's hash,
"modules": how many modules it has}. It is the server's own call, never an RPC export (no __exports__).
"""

def kept_bundle_notice(fact):
    why = fact.get("disk_error", "")
    if not why:
        why = "no reason was given"
    if fact.get("from", "kept") == "packaged":
        return ("The scripts on disk did not load: " + why +
                ". No last good scripts were kept to start on, so the server started on the scripts this release " +
                "ships; fix the scripts and they load again.")
    return ("The scripts on disk did not load: " + why +
            ". The server started on the last good scripts it kept; fix the scripts and they load again.")

def test_kept_bundle_notice():
    said = kept_bundle_notice({"from": "kept", "disk_error": "scripts/tools/ping.star:1:9: syntax error", "sha256": "ab", "modules": 3})
    if "scripts/tools/ping.star:1:9: syntax error" not in said:
        fail("the notice does not say why the scripts on disk were refused: " + said)
    if "last good scripts" not in said:
        fail("the notice does not say the server started on the last good scripts: " + said)
    if "no reason was given" not in kept_bundle_notice({}):
        fail("a notice with no reason does not say so")
    packaged = kept_bundle_notice({"from": "packaged", "disk_error": "scripts/views/theme.star:2:1: boom", "kept_error": "no_kept_bundle"})
    if "scripts this release ships" not in packaged or "theme.star:2:1: boom" not in packaged:
        fail("the packaged notice does not say what the server started on and why: " + packaged)
