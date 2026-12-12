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
                for _ in range(16):
                    login.poll()
                    clock.return_value += 60
                yield str(login.result)
        for _ in range(steps - 1):
            try:
                done, _ = enroll.prepare(home, "muse", muse_account, "/fixture", sleep=lambda _: None)
            except enroll.GrantCheckAttempted as error:
                yield str(error.status)
            else:
                yield "enrolled" if done else "fresh"


def main():
    _, _seed, steps, target, *faults = sys.argv
    if faults not in ([], ["--faulty-retry"], ["--faulty-stuck"]):
        raise SystemExit("expected [--faulty-retry | --faulty-stuck]")
    events = []

    def outage(*args):
        events.append('"check"')
        raise OSError(errno.EAGAIN, "fixture")

    retry = (lambda error: error.errno == errno.EAGAIN) if "--faulty-retry" in faults else enroll._retryable
    replacement = (lambda home: None) if "--faulty-stuck" in faults else enroll.muse_replacement
    with (
        patch.object(muse_account, "check_grant", side_effect=outage),
        patch.object(enroll, "_retryable", retry),
        patch.object(enroll, "muse_replacement", replacement),
    ):
        for event in walk(int(steps), Path(target).parent):
            events.append(f'"{event}"')
    Path(target).write_text("---- MODULE MuseGrantTraceData ----\nTrace == <<" + ", ".join(events) + ">>\n====\n")


if __name__ == "__main__":
    main()
