// The server log's line for a helper call (src/tool-helper.ts): the helper and its action, never an argument's value.

import assert from 'node:assert/strict';
import { chmodSync, mkdtempSync, rmSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { test } from 'node:test';

import { callHelper, helperWait, kHelperOutputMax, logLine } from '../../src/tool-helper.js';
import { served } from '../../src/served.js';

const kVaultDescription = served('nexus_secrets')[1];
const kRegistryDescription = served('nexus_registry')[1];

void test('a helper call logs its helper, action and exit, never an argument', () => {
    assert.equal(logLine('/srv/nexus-secrets', { action: 'exec', name: 'hunter2-job' }, 0), 'nexus-mcp: nexus-secrets exec exit 0');
    assert.equal(logLine('/srv/nexus-config', { action: 'machine set' }, 3), 'nexus-mcp: nexus-config machine set exit 3');
    assert.equal(logLine('/srv/h', { action: 'rm -rf /; $(x)' }, 'SIGTERM'), 'nexus-mcp: h - exit SIGTERM');
    assert.equal(logLine('/srv/h', undefined, 1), 'nexus-mcp: h - exit 1');
});

void test('a command run through a helper gets its own wait, from tools.json, and secrets exec says what it redacts and who may run it', () => {
    assert.equal(helperWait('nexus_secrets', 'exec'), 615);
    assert.equal(helperWait('nexus_registry', 'registry'), 615);
    assert.equal(helperWait('nexus_reserve', 'run'), 10815);
    assert.equal(helperWait('nexus_secrets', 'names'), 15);
    assert.equal(helperWait('nexus_sprint', 'take'), 615);
    assert.equal(helperWait('nexus_sprint', 'stream add'), 615);
    assert.equal(helperWait('nexus_cairn', 'exec'), 15);
    assert.match(kVaultDescription, /replaced by its name/u);
    assert.match(kVaultDescription, /secrets\.exec capability \(the admin AI has it\), or secrets\.exec-name\.<NAME> for each name in only/u);
});

void test('the registry tool says it is nova-config and records writes under the AI', () => {
    assert.match(kRegistryDescription, /^nova-config: /u);
    assert.match(kRegistryDescription, /recorded under your name/u);
    assert.match(kRegistryDescription, /needs the admin mark or the registry\.<kind>\.<op> capability/u);
});

// A helper's large output reaches the driver's answer (result-cap.ts spills it), never an error that loses it: 5 MiB
// whole (past the 4 MiB the driver once took), and past what a spill file keeps, its start and a line saying so.
void test('a helper\'s large output arrives whole, and one past the most a driver keeps says so', async () => {
    const dir = mkdtempSync(join(process.cwd(), '.tool-helper-test-'));
    try {
        const helper = join(dir, 'nexus-big');
        writeFileSync(helper, '#!/bin/sh\ncat >/dev/null\nhead -c "$2" /dev/zero | tr "\\000" x\n');
        chmodSync(helper, 0o700);
        const five = await callHelper('nexus_cairn', helper, { action: 'show' }, String(5 << 20));
        assert.equal(five.isError, false);
        assert.equal(five.content[0]?.text, 'x'.repeat(5 << 20));
        const over = await callHelper('nexus_cairn', helper, { action: 'show' }, String(kHelperOutputMax + 1));
        const got = over.content[0]?.text ?? '';
        assert.equal(over.isError, false);
        assert.ok(got.startsWith('x'.repeat(1000)));
        assert.ok(got.endsWith(`[The tool's output passed ${kHelperOutputMax} bytes, all a driver keeps of one answer: `
            + 'what is above is its start.]'), got.slice(-200));
    } finally {
        rmSync(dir, { recursive: true, force: true });
    }
});
