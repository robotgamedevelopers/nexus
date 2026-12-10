// Harness parity: the Claude driver's wall writes the AI's own tmp and no shared temporary directory (owner's security
// sweep, 2026-11-30: tmp in every wall is a per-AI tmp, never /tmp, /private/tmp or the whole TMPDIR parent). The other
// harnesses are drivers/rpc/test_parity_tmp.py, which names each of them and fails for one with no check; this is
// Claude's check, and it fails for a platform whose wall lacks the tmp or grants a shared one. No process, no time.

import assert from 'node:assert/strict';
import { test } from 'node:test';

import { claudeTmpOf } from '../../src/env.js';
import { limitOf } from '../../src/wall.js';

const kShared = ['/tmp', '/private/tmp', '/var/tmp', '/private/var/tmp', '/var/folders', '/private/var/folders'];
const shared = (p: string): boolean => kShared.some((s) => p === s || p.startsWith(`${s}/`));

void test('on every platform the wall writes its work directory and its own tmp, and no shared temporary directory', () => {
    for (const platform of ['darwin', 'linux']) {
        const own = '/srv/t/nexus-ai-w-0a1b2c3d';
        const l = limitOf('/home/n', '/home/n/w', '/home/n/.nexus/c', [], platform, { TMPDIR: own }, '/n/node', (p) => p, () => true);
        assert.ok(l.allowWrite.includes(own), `${platform}: the AI's own tmp is written`);
        assert.ok(l.allowWrite.includes(claudeTmpOf(own)), `${platform}: Claude's own short tmp is written`);
        const bad = l.allowWrite.filter((p) => shared(p) && p !== claudeTmpOf(own));
        assert.deepEqual(bad, [], `${platform}: no shared temporary directory is written`);
        assert.ok(!l.allowRead.some((p) => ['/tmp', '/private/tmp', '/var/folders'].includes(p)), `${platform}: none is read either`);
    }
});

void test('the check sees a wall that grants a shared tmp (the witness)', () => {
    const l = limitOf('/home/n', '/home/n/w', '/home/n/.nexus/c', [], 'linux', { TMPDIR: '/srv/t/own' }, '/n/node', (p) => p, () => true);
    const planted = [...l.allowWrite, '/tmp'];
    assert.deepEqual(planted.filter((p) => shared(p) && p !== claudeTmpOf('/srv/t/own')), ['/tmp']);
});
