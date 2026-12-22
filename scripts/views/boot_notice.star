"""What the person is told when the server starts on the last good scripts it kept (roadmap 3.4).

The server calls this on the kept bundle itself: it compiled and passed its checks when it was kept, so it can say
this while the scripts on disk cannot. fact is {"disk_error": the first line of why the scripts on disk were refused,
"kept_sha256": the kept bundle's hash, "modules": how many modules it has}. It is the server's own call, never an
RPC export (no __exports__).
"""

def kept_bundle_notice(fact):
    why = fact.get("disk_error", "")
    if not why:
        why = "no reason was given"
    return ("The scripts on disk did not load: " + why +
            ". The server started on the last good scripts it kept; fix the scripts and they load again.")

def test_kept_bundle_notice():
    said = kept_bundle_notice({"disk_error": "scripts/tools/ping.star:1:9: syntax error", "kept_sha256": "ab", "modules": 3})
    if "scripts/tools/ping.star:1:9: syntax error" not in said:
        fail("the notice does not say why the scripts on disk were refused: " + said)
    if "last good scripts" not in said:
        fail("the notice does not say the server started on the last good scripts: " + said)
    if "no reason was given" not in kept_bundle_notice({}):
        fail("a notice with no reason does not say so")
