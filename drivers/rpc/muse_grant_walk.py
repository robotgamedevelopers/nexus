"""Walk one staged Muse sign-in and each later explicit recovery with a failed subscription check.
The reversed witness restores the old EAGAIN retry rule. All grants, processes and time are synthetic.
"""

import errno
import sys
import tempfile
from pathlib import Path
from unittest.mock import patch

from nexus_rpc import enroll, muse_account
from test_enroll import EnrollmentRecovery


def walk(steps, directory):
    fixture = EnrollmentRecovery()
    with tempfile.TemporaryDirectory(dir=directory) as root:
        home = Path(root)
        with muse_account.staged_login(home) as (stage, promote):
            fixture.write_grant(stage, "muse", "fixture")
            login = fixture.muse_login(home, stage, promote)
            with patch("nexus_rpc.enroll.time.monotonic", return_value=1) as clock:
                for _ in range(len(enroll.RETRY_DELAYS) + 1):
                    login.poll()
                    clock.return_value += 60
                yield "end"
        for _ in range(steps - 1):
            try:
                enroll.prepare(home, "muse", muse_account, "/fixture", sleep=lambda _: None)
            except OSError as error:
                if error.errno != errno.EAGAIN:
                    raise
            yield "end"


def main():
    _, _seed, steps, target, *faults = sys.argv
    if faults not in ([], ["--faulty-retry"]):
        raise SystemExit("expected [--faulty-retry]")
    events = []

    def outage(*args):
        events.append('"check"')
        raise OSError(errno.EAGAIN, "fixture")

    retry = (lambda error: error.errno == errno.EAGAIN) if faults else enroll._retryable
    with patch.object(muse_account, "check_grant", side_effect=outage), patch.object(enroll, "_retryable", retry):
        for event in walk(int(steps), Path(target).parent):
            events.append(f'"{event}"')
    Path(target).write_text("---- MODULE MuseGrantTraceData ----\nTrace == <<" + ", ".join(events) + ">>\n====\n")


if __name__ == "__main__":
    main()
