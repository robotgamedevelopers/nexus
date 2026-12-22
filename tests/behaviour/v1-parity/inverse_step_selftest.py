#!/usr/bin/env python3
"""Self-test of inverse_step.py with planted cases.

Runs the planted card (common/v1_check_planted.cpp, built on the real v1_check.h) in each of its modes, hands each
outcome to the inverse step as ctest would record it, and checks the verdict: only the exact expected failure passes;
a sanitizer's exit after the PARITY line, a broken rig, a crash, a timeout, one check fewer or one more, and a wrong
expected_fail list are each red, named by their cause. Then one whole run of inverse_step.main() over a planted
Test.xml and JUnit file checks the files are read as the job writes them.

    python3 -I inverse_step_selftest.py --planted <build>/.../v1_parity_planted_card

Exit 0 every planted case got its verdict; 1 one did not (each named); 2 could not run (no planted card).
"""
import argparse
import contextlib
import importlib.util
import io
import os
import subprocess
import sys
import tempfile
from pathlib import Path
from xml.sax.saxutils import escape

HERE = Path(__file__).resolve().parent
SUITE = 'v1_parity_planted'


def load_inverse_step():
    spec = importlib.util.spec_from_file_location('inverse_step', HERE / 'inverse_step.py')
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def run_planted(binary, mode, parity_dir):
    env = dict(os.environ, NEXUS_PARITY_DIR=parity_dir)
    p = subprocess.run([binary, mode], capture_output=True, text=True, timeout=60, env=env)
    return p.returncode, p.stdout + p.stderr


def record(rc, output, reason=None):
    """What ctest -T Test records: Exit Value and Exit Code text (neither for a test that passed; no Exit Value for a
    signal), and the output."""
    if rc == 0 and reason is None:
        return {'status': 'passed', 'skipped': False, 'output': output, 'exit': None, 'completion': 'Completed',
                'reason': ''}
    if reason is None:
        reason = 'Failed' if rc > 0 else 'Subprocess aborted'
    return {'status': 'failed', 'skipped': False, 'output': output,
            'exit': rc if rc >= 0 else None, 'completion': 'Completed', 'reason': reason}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--planted', required=True)
    a = ap.parse_args()
    if not os.access(a.planted, os.X_OK):
        print(f'COULD NOT RUN: no planted card at {a.planted!r}')
        return 2
    inv = load_inverse_step()
    failures = []
    ran = 0

    def expect(label, rec, floor, want_ok, want_words=(), parity_dir=''):
        nonlocal ran
        ran += 1
        problems, ok = inv.judge(SUITE, rec, floor, parity_dir)
        text = '\n'.join(problems)
        if want_ok:
            if problems or not ok:
                failures.append(f'{label}: want the expected failure, got: {text or "no verdict"}')
            return
        if not problems:
            failures.append(f'{label}: want red, got green ({ok})')
            return
        missing = [w for w in want_words if w not in text]
        if missing:
            failures.append(f'{label}: red, but the cause does not say {missing}: {text}')

    with tempfile.TemporaryDirectory() as tmp:
        outs = {}
        for mode in ('exact', 'setup', 'unlisted', 'unmatched', 'passes', 'all-pass', 'leak', 'ubsan', 'abort'):
            pdir = os.path.join(tmp, mode)
            os.makedirs(pdir)
            outs[mode] = (*run_planted(a.planted, mode, pdir), pdir)

        rc, out, pdir = outs['exact']
        if rc != 1 or 'PARITY v1_parity_planted passed=3 failed=1' not in out:
            failures.append(f'planted exact: want exit 1 and passed=3 failed=1, got exit {rc}:\n{out}')
        # The exact count passes; one fewer or one more is red.
        expect('exact match', record(rc, out), 3, True, parity_dir=pdir)
        expect('one fewer than the floor', record(rc, out), 4, False, ['passed 3, inventory records 4'], pdir)
        expect('one more than the floor', record(rc, out), 2, False, ['raise the number'], pdir)
        # A LeakSanitizer report at exit comes after the PARITY line: exit 23 is red, with or without its text.
        rc23, out23, pdir23 = outs['leak']
        if rc23 != 23 or 'PARITY v1_parity_planted passed=3 failed=1' not in out23:
            failures.append(f'planted leak: want exit 23 after a PARITY line, got exit {rc23}:\n{out23}')
        expect('exit 23 after PARITY', record(rc23, out23), 3, False, ['exit 23', 'LeakSanitizer'], pdir23)
        cut = out23.split('==4242==')[0]
        expect('exit 23, report cut off', record(23, cut), 3, False, ['exit 23', 'LeakSanitizer'], pdir23)
        # Sanitizer text with exit 1.
        expect('LeakSanitizer text with exit 1', record(1, out23), 3, False, ['sanitizer'], pdir23)
        rcu, outu, pdiru = outs['ubsan']
        expect('runtime error: after PARITY', record(rcu, outu), 3, False, ['runtime error:'], pdiru)
        # Exit 2 is a broken rig, never the expected failure, and prints no PARITY line.
        rc2, out2, pdir2 = outs['setup']
        if rc2 != 2 or 'PARITY' in out2 or 'V1-SETUP-FAILED v1_parity_planted' not in out2:
            failures.append(f'planted setup: want exit 2, a V1-SETUP-FAILED line and no PARITY line, got exit {rc2}:\n'
                            f'{out2}')
        expect('exit 2', record(rc2, out2), 0, False, ['broken rig', 'the planted rig does not open'], pdir2)
        # Exit 2 even after a PARITY line (a card that printed it and then failed its teardown).
        expect('exit 2 after PARITY', record(2, out), 3, False, ['broken rig'], pdir)
        # Another exit code with a PARITY line.
        expect('exit 3 after PARITY', record(3, out), 3, False, ['exit 3', 'only exit 1'], pdir)
        # A crash after the PARITY line, a timeout, no exit status, a pass.
        rca, outa, pdira = outs['abort']
        expect('abort after PARITY', record(rca, outa), 3, False, ['Subprocess aborted'], pdira)
        expect('SEGFAULT', record(-11, out, 'SEGFAULT'), 3, False, ['SEGFAULT'], pdir)
        expect('timeout', record(1, out, 'Timeout'), 3, False, ['timed out'], pdir)
        no_exit = record(1, out)
        no_exit['exit'] = None
        expect('no exit status', no_exit, 3, False, ['no exit status'], pdir)
        rcp, outp, pdirp = outs['all-pass']
        expect('passes outright', record(rcp, outp), 4, False, ['now passes'], pdirp)
        # FAIL_REGULAR_EXPRESSION makes ctest record a sanitizer report at exit 0 as failed, Exit Value 0.
        expect('exit 0 with a sanitizer report', record(0, outp + '\n' + out23.split('PARITY')[-1], 'Failed'), 4,
               False, ['sanitizer'], pdirp)
        # The card's own expected_fail list must be exact.
        rcl, outl, pdirl = outs['unlisted']
        expect('failing case not listed', record(rcl, outl), 3, False, ['case c fails but is not in'], pdirl)
        rcm, outm, pdirm = outs['unmatched']
        expect('list entry matches no case', record(rcm, outm), 3, False, ['names never-ran'], pdirm)
        rcq, outq, pdirq = outs['passes']
        expect('listed case passes', record(rcq, outq), 4, False, ['case b is in', 'take it off'], pdirq)
        # A card without the helper (no V1-CARD line), and a PARITY line for another suite.
        bare = '\n'.join(ln for ln in out.splitlines() if not ln.startswith('V1-CARD'))
        expect('no V1-CARD line', record(1, bare), 3, False, ['V1-CARD'], pdir)
        expect('PARITY names another suite', record(1, out.replace('PARITY v1_parity_planted', 'PARITY other')), 3,
               False, ['PARITY line names other'], '')
        # Output cut before its PARITY line, while the sidecar has it.
        head = out.split('PARITY ')[0]
        expect('output cut before PARITY', record(1, head), 3, False, ['output was cut'], pdir)

        # One whole run of main() over planted files: Test.xml (exit 1) and JUnit, then the same with exit 23.
        for label, exit_value, want_rc in (('main, exact', 1, 0), ('main, exit 23', 23, 1)):
            ran += 1
            work = Path(tmp) / label.replace(' ', '').replace(',', '-')
            (work / 'Testing' / '20261222-0000').mkdir(parents=True)
            body = out if exit_value == 1 else out23
            (work / 'Testing' / '20261222-0000' / 'Test.xml').write_text(
                '<?xml version="1.0" encoding="UTF-8"?>\n<Site><Testing>\n'
                f'<Test Status="failed"><Name>{SUITE}</Name><Results>\n'
                f'<NamedMeasurement type="text/string" name="Exit Code"><Value>Failed</Value></NamedMeasurement>\n'
                f'<NamedMeasurement type="text/string" name="Exit Value"><Value>{exit_value}</Value></NamedMeasurement>\n'
                '<NamedMeasurement type="text/string" name="Completion Status"><Value>Completed</Value>'
                '</NamedMeasurement>\n'
                f'<Measurement><Value>{escape(body)}</Value></Measurement>\n'
                '</Results></Test>\n</Testing></Site>\n')
            (work / 'junit.xml').write_text(
                '<?xml version="1.0" encoding="UTF-8"?>\n<testsuite>\n'
                f'<testcase name="{SUITE}" classname="{SUITE}" status="fail"><failure message="Failed"/>'
                f'<system-out>{escape(body)}</system-out></testcase>\n</testsuite>\n')
            (work / 'names.txt').write_text(SUITE + '\n')
            (work / 'expected-fail.tsv').write_text(f'{SUITE}\t3\tplanted\tself-test\n')
            for f in ('gate-names.txt', 'gate.txt', 'notrun-names.txt', 'not-run.tsv'):
                (work / f).write_text('')
            argv = ['inverse_step.py', '--names', str(work / 'names.txt'), '--tsv', str(work / 'expected-fail.tsv'),
                    '--junit', str(work / 'junit.xml'), '--build', str(work), '--parity-dir', outs['exact'][2],
                    '--gate-names', str(work / 'gate-names.txt'), '--gate-list', str(work / 'gate.txt'),
                    '--not-run-names', str(work / 'notrun-names.txt'), '--not-run-tsv', str(work / 'not-run.tsv')]
            saved = sys.argv
            err = io.StringIO()
            try:
                sys.argv = argv
                with contextlib.redirect_stderr(err), contextlib.redirect_stdout(io.StringIO()):
                    got = inv.main()
            finally:
                sys.argv = saved
            if got != want_rc:
                failures.append(f'{label}: inverse_step.main() returned {got}, want {want_rc}: {err.getvalue()}')
            elif want_rc and 'exit 23' not in err.getvalue():
                failures.append(f'{label}: red, but not named by its exit 23: {err.getvalue()}')

    for f in failures:
        print('FAIL ' + f)
    print(f'inverse_step self-test: {ran} planted cases, {len(failures)} wrong')
    return 1 if failures else 0


if __name__ == '__main__':
    sys.exit(main())
