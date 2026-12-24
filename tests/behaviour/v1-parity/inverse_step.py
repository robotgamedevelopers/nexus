#!/usr/bin/env python3
"""Inverse step for tests labelled v1-parity-expected-fail.

A marked test is its expected failure only when all of these hold (anything else is red, named by its cause):
  - ctest ran it and recorded its exit status (the job runs ctest with -T Test, whose Test.xml has "Exit Value");
  - it exited exactly 1 (exit 2 is a broken rig: a SETUP check failed; 0 is a pass; any other code, a signal or a
    timeout is not a behaviour failure);
  - its output has no sanitizer report and no "runtime error:" (a report at exit can come after the PARITY line);
  - it used tests/behaviour/v1-parity/common/v1_check.h: one V1-CARD line, agreeing with the PARITY line after it;
  - the card's own expected_fail list is exact: no V1-UNLISTED, V1-LIST-UNMATCHED or V1-LIST-PASSES line;
  - its PARITY line names it, its passed count equals the floor in expected-fail.tsv, and its checks (passed plus
    failed) equal the total there, so a failing check that stops running (a step skipped) is red as well.

With --gate it judges the gate instead (the tests labelled v1-parity and not marked): each must pass, and a gate card
must also show it ran its checks: exactly one V1-CARD line naming it with failed=0, then one PARITY line naming it with
failed=0 and passed equal to the card's checks, and no sanitizer text. A card that returns 0 before finish() prints
neither line and is red. The few gate tests that are not cards (a self-test, a fixture check) are named in gate.txt
with a second, tab-separated field saying why; such a test must pass and must print no V1-CARD line.
"""

import argparse
import re
import sys
import xml.etree.ElementTree as ET
from pathlib import Path

PARITY_RE = re.compile(r"^PARITY (\S+) passed=(-?\d+) failed=(-?\d+)$")
CARD_RE = re.compile(r"^V1-CARD (\S+) checks=(\d+) failed=(\d+) cases=(\d+) listed=(\d+) list=(yes|no)$")
LIST_RE = re.compile(r"^(V1-UNLISTED|V1-LIST-UNMATCHED|V1-LIST-PASSES) (\S+) (\S+)$")
SETUP_RE = re.compile(r"^V1-SETUP-FAILED .*$", re.M)
# A sanitizer's report (AddressSanitizer, LeakSanitizer, UndefinedBehaviorSanitizer, ThreadSanitizer, MemorySanitizer)
# or UBSan's one-line diagnostic.
SANITIZER_RE = re.compile(r"(\b\w*Sanitizer\b|runtime error:)")
# Exit codes a sanitizer uses by default, named when the output was cut before its report.
SANITIZER_EXITS = {23: 'LeakSanitizer (its exit code 23)', 66: 'a sanitizer (exit code 66)'}
LIST_WHY = {
    'V1-UNLISTED': 'case {case} fails but is not in the card\'s expected_fail list',
    'V1-LIST-UNMATCHED': 'the card\'s expected_fail list names {case}, which matches no case it ran',
    'V1-LIST-PASSES': 'case {case} is in the card\'s expected_fail list but passes: take it off',
}

def parse_tsv(path):
    rows = {}
    for lineno, raw in enumerate(Path(path).read_text().splitlines(), 1):
        if not raw.strip() or raw.startswith('#'):
            continue
        parts = raw.split('\t')
        if len(parts) != 5:
            raise SystemExit(f'{path}:{lineno}: want 5 tab-separated fields (suite, passed, checks, reason, row)')
        name, passed, checks, reason, row = parts
        if name in rows:
            raise SystemExit(f'{path}:{lineno}: duplicate {name}')
        if not passed.isdigit() or not checks.isdigit():
            raise SystemExit(f'{path}:{lineno}: passed and checks are integers')
        if int(checks) <= int(passed):
            raise SystemExit(f'{path}:{lineno}: checks must be more than passed (a marked suite fails at least one)')
        if not reason or not row:
            raise SystemExit(f'{path}:{lineno}: reason and row are required')
        rows[name] = (int(passed), int(checks))
    return rows

def last_parity(text):
    found = None
    for line in (text or '').splitlines():
        m = PARITY_RE.match(line.strip())
        if m:
            found = (m.group(1), int(m.group(2)), int(m.group(3)))
    return found

def child_text(el):
    return ''.join(el.itertext()) if el is not None else ''

def load_junit(path):
    info = {}
    if not path or not Path(path).is_file():
        return info
    root = ET.parse(path).getroot()
    cases = root.findall('.//testcase')
    for case in cases:
        name = case.get('name') or ''
        status = (case.get('status') or '').lower()
        skipped = case.find('skipped') is not None
        failure = case.find('failure')
        error = case.find('error')
        out = child_text(case.find('system-out'))
        err = child_text(case.find('system-err'))
        fail_txt = child_text(failure) + child_text(error)
        info[name] = {
            'status': status,
            'skipped': skipped,
            'output': out + '\n' + err + '\n' + fail_txt,
            'exit': None,
            'completion': '',
            'reason': (failure.get('message') if failure is not None else '') or '',
        }
        for prop in case.findall('./properties/property'):
            key = (prop.get('name') or '').lower()
            val = prop.get('value') if prop.get('value') is not None else (prop.text or '')
            if key in ('exit code', 'exit value'):
                try:
                    info[name]['exit'] = int(val, 0)
                except ValueError:
                    pass
            if key == 'completion status':
                info[name]['completion'] = val
    return info

def load_test_xml(build):
    info = {}
    if not build:
        return info
    paths = sorted(Path(build).glob('Testing/**/Test.xml'), key=lambda p: p.stat().st_mtime)
    if not paths:
        return info
    root = ET.parse(paths[-1]).getroot()
    for test in root.findall('.//Test'):
        name_el = test.find('Name')
        if name_el is None or not name_el.text:
            continue
        name = name_el.text.strip()
        status = (test.get('Status') or '').lower()
        exit_code = None
        completion = ''
        reason = ''
        output = ''
        for meas in test.findall('.//NamedMeasurement'):
            key = meas.get('name') or ''
            val_el = meas.find('Value')
            val = val_el.text if val_el is not None and val_el.text else ''
            if key == 'Exit Value' and val:
                try:
                    exit_code = int(val, 0)
                except ValueError:
                    pass
            if key == 'Exit Code':
                reason = val
            if key == 'Completion Status':
                completion = val
        meas_out = test.find('./Results/Measurement/Value')
        if meas_out is not None and meas_out.text:
            output = meas_out.text
        info[name] = {'status': status, 'skipped': status in ('notrun', 'not run', 'disabled'),
                      'output': output, 'exit': exit_code, 'completion': completion, 'reason': reason}
    return info

def merge(primary, extra):
    out = dict(primary)
    for name, rec in extra.items():
        cur = out.setdefault(name, {'status': '', 'skipped': False, 'output': '', 'exit': None, 'completion': '',
                                    'reason': ''})
        if not cur.get('status') and rec.get('status'):
            cur['status'] = rec['status']
        cur['skipped'] = cur.get('skipped') or rec.get('skipped')
        if cur.get('exit') is None and rec.get('exit') is not None:
            cur['exit'] = rec['exit']
        if rec.get('completion') and not cur.get('completion'):
            cur['completion'] = rec['completion']
        if rec.get('reason') and not cur.get('reason'):
            cur['reason'] = rec['reason']
        if rec.get('output'):
            # Lines are read from one copy (the JUnit one when there is one, else Test.xml's), so no line is seen
            # twice; a sanitizer is looked for in both.
            cur['all_output'] = (cur.get('all_output') or cur.get('output') or '') + '\n' + rec['output']
            cur['output'] = rec['output']
    return out

def sidecar(directory, name):
    if not directory:
        return None
    path = Path(directory) / name
    if not path.is_file():
        return None
    return last_parity(path.read_text(errors='replace'))


def parse_not_run(path):
    names = []
    seen = set()
    for lineno, raw in enumerate(Path(path).read_text().splitlines(), 1):
        if not raw.strip() or raw.startswith('#'):
            continue
        parts = raw.split('	')
        if len(parts) != 2:
            raise SystemExit(f'{path}:{lineno}: want test and reason')
        name, reason = parts
        if not name or not reason or any(ch.isspace() for ch in name):
            raise SystemExit(f'{path}:{lineno}: test and reason are required')
        if name in seen:
            raise SystemExit(f'{path}:{lineno}: duplicate {name}')
        seen.add(name)
        names.append(name)
    return names

def parse_gate_list(path):
    """gate.txt: name, or name<TAB>why it is not a card. Returns {name: why or None}."""
    rows = {}
    for lineno, raw in enumerate(Path(path).read_text().splitlines(), 1):
        if not raw.strip() or raw.startswith('#'):
            continue
        parts = raw.split('\t')
        name = parts[0].strip()
        if not name or any(ch.isspace() for ch in name) or len(parts) > 2:
            raise SystemExit(f'{path}:{lineno}: want a test name, or a test name and why it is not a card')
        if name in rows:
            raise SystemExit(f'{path}:{lineno}: duplicate {name}')
        why = parts[1].strip() if len(parts) == 2 else None
        if len(parts) == 2 and not why:
            raise SystemExit(f'{path}:{lineno}: {name}: the not-a-card field is empty')
        rows[name] = why
    return rows

def require_same(kind, selected, listed, errors):
    sel, exp = set(selected), set(listed)
    if sel == exp:
        return
    only_sel = sorted(sel - exp)
    only_exp = sorted(exp - sel)
    if only_sel:
        errors.append(kind + ': labelled but missing from the list: ' + ', '.join(only_sel))
    if only_exp:
        errors.append(kind + ': listed but not labelled: ' + ', '.join(only_exp))

def lines_of(output, regex):
    return [m for m in (regex.match(ln.strip()) for ln in (output or '').splitlines()) if m]


def judge(name, rec, want, parity_dir):
    """(errors, ok line) for one marked test; errors are named by their cause. want is expected-fail.tsv's
    (passed, checks), or None for a suite it does not list."""
    if rec is None:
        return [f'{name}: Not Run (no ctest result)'], None
    status = (rec.get('status') or '').lower()
    completion = rec.get('completion') or ''
    reason = (rec.get('reason') or '').strip()
    if rec.get('skipped') or status in ('notrun', 'not run', 'disabled', 'skipped') or 'not run' in completion.lower():
        return [f'{name}: Not Run (a missing binary or fixture does not count as the expected failure)'], None
    output = rec.get('output') or ''
    everything = rec.get('all_output') or output
    exit_code = rec.get('exit')
    sanitizer = SANITIZER_RE.search(everything)
    if reason.lower() == 'timeout' or 'timeout' in completion.lower():
        return [f'{name}: timed out (a time limit, not the expected failure: its count was never reached)'], None
    if reason and reason.lower() not in ('failed', 'passed'):
        return [f'{name}: ended by {reason} (a crash or signal, not the expected failure)'], None
    if exit_code is None and status in ('passed', 'pass'):
        # ctest's Test.xml records no Exit Code or Exit Value for a test that passed.
        if sanitizer:
            return [f'{name}: passed with a sanitizer report ({sanitizer.group(1)})'], None
        return [f'{name} now passes: remove v1-parity-expected-fail'], None
    if exit_code is None:
        return [f'{name}: no exit status recorded (the job runs ctest with -T Test; without its Test.xml no '
                f'failure can be told from a crash or a broken rig)'], None
    if exit_code == 2:
        setup = SETUP_RE.search(everything)
        return [f'{name}: broken rig (exit 2: ' + (setup.group(0) if setup else 'a SETUP check failed or the fixture '
                'is missing') + '); a rig failure is never the expected failure'], None
    if exit_code == 0 or status in ('passed', 'pass'):
        if sanitizer:
            return [f'{name}: exit 0 with a sanitizer report ({sanitizer.group(1)})'], None
        return [f'{name} now passes: remove v1-parity-expected-fail'], None
    if exit_code != 1:
        cause = SANITIZER_EXITS.get(exit_code)
        if sanitizer:
            cause = f'a sanitizer report ({sanitizer.group(1)})'
        return [f'{name}: exit {exit_code}' + (f', {cause}' if cause else '') +
                '; only exit 1 is the expected failure (2 is a broken rig)'], None
    if sanitizer:
        return [f'{name}: exit 1 with a sanitizer report ({sanitizer.group(1)}); not the expected failure'], None
    problems = []
    from_out = last_parity(output)
    from_file = sidecar(parity_dir, name)
    if from_file and from_out and from_file != from_out:
        return [f'{name}: PARITY sidecar {from_file} disagrees with ctest output {from_out}'], None
    if from_out is None:
        if from_file:
            return [f'{name}: its output has no PARITY line but the sidecar has one: the output was cut, so what '
                    f'came after the line (a sanitizer report) cannot be seen'], None
        return [f'{name}: exit 1 without a PARITY line'], None
    suite, passed, failed = from_out
    if suite != name:
        return [f'{name}: PARITY line names {suite}'], None
    cards = lines_of(output, CARD_RE)
    if len(cards) != 1:
        problems.append(f'{name}: {len(cards)} V1-CARD lines, want 1 (every card uses '
                        f'tests/behaviour/v1-parity/common/v1_check.h)')
    else:
        c = cards[0]
        if c.group(1) != name or int(c.group(2)) != passed + failed or int(c.group(3)) != failed:
            problems.append(f'{name}: V1-CARD line "{c.group(0)}" does not agree with its PARITY line')
    for m in lines_of(output, LIST_RE):
        kind, suite_of, case = m.group(1), m.group(2), m.group(3)
        problems.append(f'{name}: {LIST_WHY[kind].format(case=case)}' +
                        ('' if suite_of == name else f' (line names {suite_of})'))
    if want is None:
        return problems, None
    floor, checks = want
    if passed < floor:
        problems.append(f'{name}: passed {passed}, inventory records {floor}')
    elif passed > floor:
        problems.append(f'{name}: raise the number (passed {passed}, inventory records {floor})')
    if passed + failed != checks:
        problems.append(f'{name}: ran {passed + failed} checks (failed {failed}), inventory records {checks}: a check '
                        f'was added or stopped running; re-measure both numbers')
    if problems:
        return problems, None
    return [], f'{name}: passed {passed} failed {failed} (floor {floor} of {checks})'


def judge_gate(name, rec, not_a_card, parity_dir):
    """(errors, ok line) for one gate test. not_a_card is gate.txt's reason, or None for a card."""
    if rec is None:
        return [f'{name}: Not Run (no ctest result)'], None
    status = (rec.get('status') or '').lower()
    completion = rec.get('completion') or ''
    reason = (rec.get('reason') or '').strip()
    if rec.get('skipped') or status in ('notrun', 'not run', 'disabled', 'skipped') or 'not run' in completion.lower():
        return [f'{name}: Not Run (a gate test that did not run is not a pass)'], None
    output = rec.get('output') or ''
    everything = rec.get('all_output') or output
    exit_code = rec.get('exit')
    if reason.lower() == 'timeout' or 'timeout' in completion.lower():
        return [f'{name}: timed out'], None
    sanitizer = SANITIZER_RE.search(everything)
    if sanitizer:
        return [f'{name}: a sanitizer report ({sanitizer.group(1)})'], None
    if status not in ('passed', 'pass') or (exit_code not in (None, 0)):
        if exit_code == 2:
            setup = SETUP_RE.search(everything)
            return [f'{name}: broken rig (exit 2' + (': ' + setup.group(0) if setup else '') + ')'], None
        cause = f'exit {exit_code}' if exit_code is not None else (reason or status or 'no exit status')
        return [f'{name}: failed ({cause}); a gate test must pass'], None
    cards = lines_of(output, CARD_RE)
    if not_a_card is not None:
        if cards:
            return [f'{name}: gate.txt says it is not a card ({not_a_card}), but it prints a V1-CARD line: '
                    f'drop its second field'], None
        return [], f'{name}: passed ({not_a_card})'
    problems = []
    if len(cards) != 1:
        problems.append(f'{name}: {len(cards)} V1-CARD lines, want 1 (a gate card ends main with '
                        f'return v1p::finish(); one that returns before it ran no checks)')
    else:
        c = cards[0]
        if c.group(1) != name:
            problems.append(f'{name}: V1-CARD line names {c.group(1)}')
        if int(c.group(3)) != 0 or int(c.group(2)) == 0:
            problems.append(f'{name}: V1-CARD line "{c.group(0)}" at exit 0: want checks > 0 and failed=0')
    parities = lines_of(output, PARITY_RE)
    from_file = sidecar(parity_dir, name)
    if not parities:
        if from_file:
            problems.append(f'{name}: its output has no PARITY line but the sidecar has one: the output was cut')
        else:
            problems.append(f'{name}: no PARITY line')
    elif len(parities) != 1:
        problems.append(f'{name}: {len(parities)} PARITY lines, want 1')
    else:
        p = parities[0]
        suite, passed, failed = p.group(1), int(p.group(2)), int(p.group(3))
        if suite != name:
            problems.append(f'{name}: PARITY line names {suite}')
        if failed != 0 or passed <= 0:
            problems.append(f'{name}: PARITY line "{p.group(0)}" at exit 0: want passed > 0 and failed=0')
        if len(cards) == 1 and int(cards[0].group(2)) != passed + failed:
            problems.append(f'{name}: V1-CARD line "{cards[0].group(0)}" does not agree with its PARITY line')
        if from_file and from_file != (suite, passed, failed):
            problems.append(f'{name}: PARITY sidecar {from_file} disagrees with ctest output')
    for m in lines_of(output, LIST_RE):
        problems.append(f'{name}: {LIST_WHY[m.group(1)].format(case=m.group(3))}')
    if problems:
        return problems, None
    return [], f'{name}: passed {passed} of {passed} checks'


def main_gate(args):
    gate = parse_gate_list(args.gate_list)
    selected = [ln.strip() for ln in Path(args.gate_names).read_text().splitlines() if ln.strip()]
    errors = []
    if not selected:
        errors.append('gate: selected no tests')
    require_same('gate', selected, list(gate), errors)
    results = merge(load_test_xml(args.build), load_junit(args.junit))
    for name in selected:
        problems, ok = judge_gate(name, results.get(name), gate.get(name), args.parity_dir)
        errors.extend(problems)
        if ok:
            print(ok)
    for msg in errors:
        print('::error::' + msg, file=sys.stderr)
    return 1 if errors else 0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--gate', action='store_true', help='judge the gate tests (--gate-names, --gate-list) instead')
    ap.add_argument('--names')
    ap.add_argument('--tsv')
    ap.add_argument('--junit', default='')
    ap.add_argument('--build', default='')
    ap.add_argument('--parity-dir', default='')
    ap.add_argument('--gate-names', required=True)
    ap.add_argument('--gate-list', required=True)
    ap.add_argument('--not-run-names')
    ap.add_argument('--not-run-tsv')
    args = ap.parse_args()
    if args.gate:
        return main_gate(args)
    for need in ('names', 'tsv', 'not_run_names', 'not_run_tsv'):
        if not getattr(args, need):
            ap.error('--' + need.replace('_', '-') + ' is required without --gate')
    names = [ln.strip() for ln in Path(args.names).read_text().splitlines() if ln.strip()]
    if not names:
        print('::error::inverse step selected no tests', file=sys.stderr)
        return 1
    inventory = parse_tsv(args.tsv)
    results = merge(load_test_xml(args.build), load_junit(args.junit))
    errors = []
    gate_selected = [ln.strip() for ln in Path(args.gate_names).read_text().splitlines() if ln.strip()]
    notrun_selected = [ln.strip() for ln in Path(args.not_run_names).read_text().splitlines() if ln.strip()]
    require_same('gate', gate_selected, list(parse_gate_list(args.gate_list)), errors)
    require_same('not-run', notrun_selected, parse_not_run(args.not_run_tsv), errors)
    selected = set(names)
    if selected != set(inventory):
        only_sel = sorted(selected - set(inventory))
        only_tsv = sorted(set(inventory) - selected)
        if only_sel:
            errors.append('labelled expected-fail but missing from expected-fail.tsv: ' + ', '.join(only_sel))
        if only_tsv:
            errors.append('in expected-fail.tsv but not labelled expected-fail: ' + ', '.join(only_tsv))
    for name in names:
        problems, ok = judge(name, results.get(name), inventory.get(name), args.parity_dir)
        errors.extend(problems)
        if ok:
            print(ok)
    for msg in errors:
        print('::error::' + msg, file=sys.stderr)
    return 1 if errors else 0

if __name__ == '__main__':
    sys.exit(main())

