"""Check the parity inventory in a full checkout with v1 history."""
from collections import Counter
from pathlib import Path
import json
import re
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
DOCS = ROOT / 'docs'
HERE = DOCS / 'parity'
V1 = '73f5e722be593105b259122f5c041f9faf5f77de'
errors = []


def git(*args):
    return subprocess.check_output(['git', *args], cwd=ROOT, text=True)


def check(label, expected, actual):
    missing = Counter(expected) - Counter(actual)
    extra = Counter(actual) - Counter(expected)
    if missing or extra:
        errors.append(f'{label} missing {list(missing)} extra or repeated {list(extra)}')
    else:
        print(len(expected), label)


def assigned(title):
    rows = inventory.split('## ' + title + '\n')[1].split('\n## ')[0]
    result = []
    for task, items in re.findall(r'^\| (\w+) \| ([^|]*) \|$', rows, re.M):
        if task == 'Task':
            continue
        if task not in tasks:
            errors.append(f'Unknown task {task} in {title}')
        result.extend(items.split())
    return result


rev = git('rev-parse', '--verify', '--end-of-options',
          (sys.argv[1] if len(sys.argv) > 1 else V1) + '^{commit}').strip()
print('Checking v1', rev)
roadmap = (DOCS / 'v2-parity-roadmap.md').read_text()
tasks = re.findall(r'^\| ([A-Z]\d+) \|', roadmap, re.M)
inventory = (HERE / 'coverage.md').read_text()
history = (DOCS / 'v2-v1-coverage.md').read_text()
ports = (ROOT / 'PORTS.md').read_text()
early = history.split('### Window, input')[1].split('## Refreshing')[0]
late = history.split('## Changes since')[1].split('### What changed')[0]
recorded = re.findall(r'\b[0-9a-f]{9}\b', early)
recorded += re.findall(r'^\| \x60([0-9a-f]{9})\x60 \|', ports.split('## Ledger')[1], re.M)
recorded += re.findall(r'^\| [^|]+ \| ([0-9a-f]{9}) \|', late, re.M)
commits = git('log', '--format=%H', '--first-parent', 'v1.0.0^..' + rev).splitlines()
check('first-parent commits', [h[:9] for h in commits], recorded)
check('roadmap tasks', tasks, re.findall(r'^\| ([A-Z]\d+) \|', inventory.split('## W rows')[0], re.M))
features = ports.split('## Feature table')[1].split('## Proposed new cards')[0]
ids = re.findall(r'^\| ([^ |]+) \|', features, re.M)
check('feature IDs', [k for k in ids if k != 'id' and not k.startswith('W')], assigned('Feature table'))
check('W rows', [k for k in ids if k.startswith('W')], assigned('W rows'))
changes = history.split('### What changed')[1].split('## Split')[0]
for group in re.findall(r'^\| \d+–\d+ \| ([^|]+) \|', inventory.split('## Owner rules')[1], re.M):
    for task in group.split():
        if task not in tasks:
            errors.append(f'Unknown owner rule task {task}')
check('later groups', re.findall(r'^- \*\*([a-z-]+)\*\*', changes, re.M), assigned('Later changes'))
tools = json.loads(git('show', rev + ':drivers/rpc/nexus_rpc/tools.json'))
check('catalog entries', list(tools), assigned('Tool catalog'))
policy = git('show', rev + ':policy/rules/client/window.star').split('\n_COMMANDS = {')[1].split('\n}')[0]
check('commands', re.findall(r'^\s*"(/[^"]+)":', policy, re.M), assigned('Commands'))
fixtures = [d.name for d in (ROOT / 'tests/behaviour/v1-parity').iterdir() if d.is_dir()]
check('named fixtures', [d for d in fixtures if not d.startswith('row-')], assigned('Fixture directories'))
for name in fixtures:
    if name.startswith('row-') and 'P' + str(int(name[4:])) not in assigned('Feature table'):
        errors.append(f'unmapped fixture {name}')
print(len(fixtures), 'fixture directories in total')
guides = git('ls-tree', '-r', '--name-only', rev, 'docs').splitlines()
check('guides', [p[5:-3] for p in guides if p.endswith('.md')], assigned('Guides'))
sections = []
mapped = []
for chapter in (DOCS / 'ui-spec').glob('[01]*.md'):
    sections += re.findall(r'^(?:#{2,5} |\*\*)(\d+(?:\.\d+)+)\b', chapter.read_text(), re.M)
for report in HERE.glob('*.md'):
    for first, last in re.findall(r'^\| (\d+(?:\.\d+)+)(?:–([\d.]+))?', report.read_text(), re.M):
        mapped.append(first)
        if last:
            prefix, start = first.rsplit('.', 1)
            end_prefix, end = last.rsplit('.', 1)
            if prefix != end_prefix or int(start) >= int(end):
                sys.exit(f'Bad section range {first}–{last}')
            mapped.extend(f'{prefix}.{i}' for i in range(int(start) + 1, int(end) + 1))
check('UI sections', sections, mapped)
if errors:
    sys.exit('\n'.join(errors))
print('Inventory only. Verify behavior separately.')
