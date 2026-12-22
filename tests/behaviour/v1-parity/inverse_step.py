#!/usr/bin/env python3
"""Inverse step for tests labelled v1-parity-expected-fail."""

import argparse
import re
import sys
import xml.etree.ElementTree as ET
from pathlib import Path

PARITY_RE = re.compile(r"^PARITY (\S+) passed=(-?\d+) failed=(-?\d+)$")
# A sanitizer report or a runtime-error line is a defect in the suite or the code under test, never the expected
# failure; ctest's FAIL_REGULAR_EXPRESSION on the after-commit suites matches the same words.
SANITIZER_RE = re.compile(r"Sanitizer|runtime error:")

def parse_tsv(path):
    rows = {}
    for lineno, raw in enumerate(Path(path).read_text().splitlines(), 1):
        if not raw.strip() or raw.startswith('#'):
            continue
        parts = raw.split('\t')
        if len(parts) != 4:
            raise SystemExit(f'{path}:{lineno}: want 4 tab-separated fields')
        name, passed, reason, row = parts
        if name in rows:
            raise SystemExit(f'{path}:{lineno}: duplicate {name}')
        if not passed.isdigit():
            raise SystemExit(f'{path}:{lineno}: passed is not an integer')
        if not reason or not row:
            raise SystemExit(f'{path}:{lineno}: reason and row are required')
        rows[name] = int(passed)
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
        output = ''
        for meas in test.findall('.//NamedMeasurement'):
            key = meas.get('name') or ''
            val_el = meas.find('Value')
            val = val_el.text if val_el is not None and val_el.text else ''
            if key in ('Exit Value', 'Exit Code') and val:
                try:
                    exit_code = int(val, 0)
                except ValueError:
                    pass
            if key == 'Completion Status':
                completion = val
        meas_out = test.find('./Results/Measurement/Value')
        if meas_out is not None and meas_out.text:
            output = meas_out.text
        info[name] = {'status': status, 'skipped': status in ('notrun', 'not run', 'disabled'),
                      'output': output, 'exit': exit_code, 'completion': completion}
    return info

def merge(primary, extra):
    out = dict(primary)
    for name, rec in extra.items():
        cur = out.setdefault(name, {'status': '', 'skipped': False, 'output': '', 'exit': None, 'completion': ''})
        if not cur.get('status') and rec.get('status'):
            cur['status'] = rec['status']
        cur['skipped'] = cur.get('skipped') or rec.get('skipped')
        if cur.get('exit') is None and rec.get('exit') is not None:
            cur['exit'] = rec['exit']
        if rec.get('completion') and not cur.get('completion'):
            cur['completion'] = rec['completion']
        if rec.get('output'):
            cur['output'] = (cur.get('output') or '') + '\n' + rec['output']
    return out

def sidecar(directory, name):
    if not directory:
        return None
    path = Path(directory) / name
    if not path.is_file():
        return None
    return last_parity(path.read_text(errors='replace'))


def parse_name_list(path):
    names = []
    seen = set()
    for lineno, raw in enumerate(Path(path).read_text().splitlines(), 1):
        if not raw.strip() or raw.startswith('#'):
            continue
        name = raw.split('	', 1)[0].strip()
        if not name or any(ch.isspace() for ch in name):
            raise SystemExit(f'{path}:{lineno}: bad test name')
        if name in seen:
            raise SystemExit(f'{path}:{lineno}: duplicate {name}')
        seen.add(name)
        names.append(name)
    return names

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

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--names', required=True)
    ap.add_argument('--tsv', required=True)
    ap.add_argument('--junit', default='')
    ap.add_argument('--build', default='')
    ap.add_argument('--parity-dir', default='')
    ap.add_argument('--gate-names', required=True)
    ap.add_argument('--gate-list', required=True)
    ap.add_argument('--not-run-names', required=True)
    ap.add_argument('--not-run-tsv', required=True)
    args = ap.parse_args()
    names = [ln.strip() for ln in Path(args.names).read_text().splitlines() if ln.strip()]
    if not names:
        print('::error::inverse step selected no tests', file=sys.stderr)
        return 1
    inventory = parse_tsv(args.tsv)
    results = merge(load_test_xml(args.build), load_junit(args.junit))
    errors = []
    gate_selected = [ln.strip() for ln in Path(args.gate_names).read_text().splitlines() if ln.strip()]
    notrun_selected = [ln.strip() for ln in Path(args.not_run_names).read_text().splitlines() if ln.strip()]
    require_same('gate', gate_selected, parse_name_list(args.gate_list), errors)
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
        rec = results.get(name)
        if rec is None:
            errors.append(f'{name}: Not Run (no ctest result)')
            continue
        status = (rec.get('status') or '').lower()
        completion = rec.get('completion') or ''
        if rec.get('skipped') or status in ('notrun', 'not run', 'disabled', 'skipped') or 'not run' in completion.lower():
            errors.append(f'{name}: Not Run (a missing binary or fixture does not count as the expected failure)')
            continue
        exit_code = rec.get('exit')
        output = rec.get('output') or ''
        if exit_code is None:
            m = re.search(r'Exit code 0x([0-9A-Fa-f]+)', output)
            if m:
                exit_code = int(m.group(1), 16)
        if exit_code == 2:
            errors.append(f'{name}: exit 2 is a missing fixture, not an expected failure')
            continue
        if status in ('passed', 'pass'):
            errors.append(f'{name} now passes: remove v1-parity-expected-fail')
            continue
        if SANITIZER_RE.search(output):
            errors.append(f'{name}: a sanitizer or runtime error in its output is a defect, not the expected failure')
            continue
        if exit_code is not None and exit_code != 1:
            errors.append(f'{name}: exit {exit_code}: a marked suite fails by exit 1 after its PARITY line; '
                          'any other exit is a crash or a broken rig')
            continue
        from_out = last_parity(output)
        from_file = sidecar(args.parity_dir, name)
        got = from_file or from_out
        if from_file and from_out and from_file != from_out:
            errors.append(f'{name}: PARITY sidecar {from_file} disagrees with ctest output {from_out}')
            continue
        if got is None:
            errors.append(f'{name}: failed without a PARITY line (crash, timeout, or exit other than the recorded checks)')
            continue
        suite, passed, failed = got
        if suite != name:
            errors.append(f'{name}: PARITY line names {suite}')
            continue
        want = inventory.get(name)
        if want is None:
            continue
        if passed < want:
            errors.append(f'{name}: passed {passed}, inventory records {want}')
        elif passed > want:
            errors.append(f'{name}: raise the number (passed {passed}, inventory records {want})')
        else:
            print(f'{name}: passed {passed} failed {failed} (floor {want})')
    for msg in errors:
        print('::error::' + msg, file=sys.stderr)
    return 1 if errors else 0

if __name__ == '__main__':
    sys.exit(main())

