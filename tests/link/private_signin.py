"""Exercise the private sign-in page without a browser or an external provider.

`visit <page> <account home> <vendor host> [<device code>]`: open the local page as the person's browser would, wait
until it offers the vendor's sign-in link (on <vendor host>, and the device code when one is given), then approve as
the vendor would: the FAKE vendor CLI (tests/link/fake_vendor.cpp) left `fake-vendor-waiting` in the directory its grant
goes in, under the account's harness home, and `fake-vendor-approved` beside it lets it finish. The vendor's link is
read from the page and never fetched. Exit 0 only when the page offered that link and then said signed in.

Any other words: the sign-in helper itself (drivers/rpc/nexus_rpc/enroll.py), with the server's arguments.
"""

import http.cookiejar
import json
import sys
import time
import urllib.request
from pathlib import Path
from urllib.parse import urlsplit


def approve(home):
    waiting = list(Path(home).rglob("fake-vendor-waiting"))
    if len(waiting) != 1:
        print(f"private_signin: {len(waiting)} vendor logins waiting under the account's home", file=sys.stderr)
        return False
    (waiting[0].parent / "fake-vendor-approved").touch(mode=0o600)
    return True


def visit(url, home, host, code):
    opener = urllib.request.build_opener(
        urllib.request.ProxyHandler({}),
        urllib.request.HTTPCookieProcessor(http.cookiejar.CookieJar()),
    )
    with opener.open(url, timeout=3) as response:
        assert b"fixture-account" in response.read()
    offered = False
    deadline = time.monotonic() + 30
    while time.monotonic() < deadline:
        with opener.open(url + "/status", timeout=3) as response:
            status = json.load(response)
        if status["phase"] != "pending":
            if not offered:
                print("private_signin: the page ended before it offered the vendor's link", file=sys.stderr)
            elif status["phase"] != "signed-in":
                print(f"private_signin: the vendor approved, and the page said {status['phase']}", file=sys.stderr)
            return 0 if offered and status["phase"] == "signed-in" else 1
        if status["url"] and not offered:
            if urlsplit(status["url"]).netloc != host or (code and status["code"] != code):
                print("private_signin: the page offered another host or code", file=sys.stderr)
                return 1
            if not approve(home):
                return 1
            offered = True
        time.sleep(0.02)
    print("private_signin: the page did not finish in 30 s", file=sys.stderr)
    return 1


if __name__ == "__main__":
    if sys.argv[1] == "visit":
        sys.exit(visit(sys.argv[2], sys.argv[3], sys.argv[4], sys.argv[5] if len(sys.argv) > 5 else ""))
    # The server spawns this fixture with the same provider, binary and account arguments as its installed entry point.
    sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "drivers/rpc"))
    from nexus_rpc.enroll import main

    sys.exit(main())
