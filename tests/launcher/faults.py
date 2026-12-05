"""The reference with one fault taken (docs/launcher.md, "Faults"): `python -I faults.py <fault> <command> ...` runs
nexus_policy's command as `python -I -m nexus_policy <command> ...` does, with one branch taken on purpose that no
input reaches on its own. The native launcher built with its faults (tests/server launcher_faults) takes the same
branch from NEXUS_LAUNCHER_FAULT (src/server/launcher.cpp fault()); the corpus's faults.json holds the cases."""

import errno
import os
import pathlib
import shutil
import signal
import subprocess
import sys
import tempfile

import ai_identity
import nexus_policy
import nova_steer


class _Os:
    """A module's os with one call replaced: everything else is os's own."""

    def __init__(self, **calls):
        self.__dict__.update(calls)

    def __getattr__(self, name):
        return getattr(os, name)


def _refuse(number):
    def call(*args, **kwargs):
        raise PermissionError(number, os.strerror(number), *args[:1])
    return call


def _no_temporary_directory(path, *args, **kwargs):
    # tempfile.gettempdir()'s trial file is refused in every candidate; every other file tempfile makes is made.
    if sys._getframe(1).f_code.co_name == "_get_default_tempdir":
        raise PermissionError(errno.EACCES, os.strerror(errno.EACCES), path)
    return os.open(path, *args, **kwargs)


_run = subprocess.run


def _program_timeout(argv, *args, **kwargs):
    # The program answers, and its time is up as it does: what it did, it did (the registry's calls).
    done = _run(argv, *args, **kwargs)
    if kwargs.get("timeout") == 10:
        raise subprocess.TimeoutExpired(argv, 10)
    return done


def _evaluator_never_answers(profile, context, reply):
    # The forked evaluator's whole life (nexus_policy.evaluate_in_child): it never answers.
    signal.pause()
    return 1


def _time_up():
    # decision's clock: the deadline is set at the first reading, and every later one is past it, so its time is up at
    # once, with no waiting (the native launcher's fault sets its deadline to now).
    readings = iter([0.0])
    return lambda: next(readings, float(nexus_policy.EVALUATION_SECONDS) + 1.0)


_write_text = pathlib.Path.write_text
_commands = sorted({command for command, _, _ in nova_steer.STEER})


def _disk_full(self, data, *args, **kwargs):
    # Every stand-in after the first: the disk is full as it is written.
    if self.parent.name.startswith(".nexus-nova-") and self.name in _commands[1:]:
        raise OSError(errno.ENOSPC, os.strerror(errno.ENOSPC))
    return _write_text(self, data, *args, **kwargs)


_rename = os.rename


def _race(source, target):
    # Another launcher places the same table first: its directory is there when this one's rename comes.
    source, target = pathlib.Path(source), pathlib.Path(target)
    if source.name.startswith(".nexus-nova-") and target.name.startswith("nexus-nova-stand-ins-"):
        other = target.parent / ".nexus-nova-other"
        shutil.copytree(source, other)
        _rename(other, target)
    return _rename(source, target)


def take(fault):
    if fault == "program-timeout":
        subprocess.run = _program_timeout
    elif fault == "evaluator-timeout":
        nexus_policy.evaluate_in_child = _evaluator_never_answers
        nexus_policy.decision.__defaults__ = (nexus_policy.EVALUATION_SECONDS, _time_up())
    elif fault == "evaluator-silent":
        nexus_policy.evaluate_in_child = lambda profile, context, reply: 3
    elif fault == "no-temporary-directory":
        tempfile._os = _Os(open=_no_temporary_directory)
    elif fault == "stand-ins-disk-full":
        pathlib.Path.write_text = _disk_full
    elif fault == "stand-ins-race":
        os.rename = _race
    elif fault == "no-o-tmpfile":
        tempfile._O_TMPFILE_WORKS = False
    elif fault == "home-eperm":
        ai_identity.os = _Os(listdir=_refuse(errno.EPERM))
    else:
        print(f"faults.py: no fault named {fault}", file=sys.stderr)
        sys.exit(2)


if __name__ == "__main__":
    if len(sys.argv) < 2:
        print("usage: faults.py <fault> <command> [<argument>...]", file=sys.stderr)
        sys.exit(2)
    take(sys.argv[1])
    sys.argv = [nexus_policy.__file__, *sys.argv[2:]]
    sys.exit(nexus_policy.cli())
