"""Run the pinned upstream role fixtures inside a disposable guest with loopback networking only.

The builder supplies the functional Go test binary and a staged Nexus release.
The tests may administer the guest. They must never receive a host mount or provider credentials.
"""
import argparse
import os
import sys
from pathlib import Path
import re
import shlex
import subprocess
import tempfile

CASES = {
    "audit": "TestFunctionalAuditNamesWhatIsMissing",
    "ci-rules": "TestCIRulesApplyWritesThePushBranches",
    "github-runners": "TestFunctionalRecordRefusesRunnersWithoutScopes",
    "health": "TestFunctionalDiskCleanKeepsWorkQuarantineAndProcessState",
    "join": "TestFunctionalJoinCheckReportsTheSeatItFound",
    "netwatch": "TestFunctionalNetwatch",
    "postgres": "TestFunctionalPostgresPasswordFileIsWholeOrAbsent",
    "prompt": "TestFunctionalPromptManagedBlock",
    "redis": "TestFunctionalRedisRefusesAnEmptyPasswordFile",
    "runner-packages": "TestFunctionalRunnerPackagesVMKernelHook",
    "sdk-toolchain": "TestFunctionalSDKShareHeldMoveKeepsEachPath",
    "seat": "TestFunctionalSeatRefusesAKeyAgeKeygenCannotRead",
    "secrets-refresh": "TestSecretsRefreshSymlinkScanFollowsOnlyTheStoreRoot",
    "services": "TestServicesPlayTimersOnlyForEveryRows",
    "ssh-names": "TestFunctionalSSHNamesHostKeyMismatchFailsAndLocalErrorsAreNoRefusal",
    "tailscale": "TestFunctionalTailscaleSSHOffKeepsTheControlNodesWayIn",
    "windows-runners": "TestFunctionalWindowsAdminRunnerInstallArgs",
}

def check(stage, suite):
    if not Path("/sys/class/net").exists() or sorted(p.name for p in Path("/sys/class/net").iterdir()) != ["lo"]:
        raise SystemExit("Run these fixtures inside a disposable offline Linux guest")
    if os.geteuid() == 0:
        raise SystemExit("Run as the guest's disposable unprivileged login")
    bundle = stage / "drivers/fleet"
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        for directory in ("bin", "home", "tmp"):
            (root / directory).mkdir()
        cli = root / "bin/ansible-playbook"
        interpreter = shlex.quote(str(bundle / "python/bin/python3.13"))
        cli.write_text(f'#!/bin/sh\nexec {interpreter} -IB -m ansible.cli.playbook "$@"\n')
        cli.chmod(0o700)
        (root / "bin/age-keygen").symlink_to(stage / "bin/nexus-age-keygen")
        env = {
            "HOME": str(root / "home"),
            "TMPDIR": str(root / "tmp"),
            "PATH": f"{root}/bin:{stage}/bin:/usr/bin:/bin:/usr/sbin:/sbin",
            "ANSIBLE_CONFIG": str(bundle / "ansible.cfg"),
            "ANSIBLE_COLLECTIONS_PATH": str(bundle / "collections"),
            "ANSIBLE_REMOTE_TEMP": str(root / "tmp/remote"),
        }
        args = [suite, "-test.v", "-test.parallel=3", "-test.timeout=12m", "-test.run",
                "^(" + "|".join(CASES.values()) + ")$"]
        result = subprocess.run(args, cwd=bundle / "plays", env=env, text=True, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT)
        statuses = {case: status for status, case in
                    re.findall(r"^--- (PASS|SKIP|FAIL): (\w+) ", result.stdout, re.M)}
        for play, case in CASES.items():
            print(f"{play}: {statuses.get(case, 'missing')} ({case})")
        if result.returncode or any(statuses.get(case) != "PASS" for case in CASES.values()):
            print(result.stdout, file=sys.stderr)
            raise SystemExit(1)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ("stage", "suite"):
        parser.add_argument(key, type=Path)
    opts = parser.parse_args()
    check(opts.stage.resolve(), opts.suite.resolve())
