// The server log's line for a helper call (src/tool-helper.ts): the helper and its action, never an argument's value.

import assert from 'node:assert/strict';
import { test } from 'node:test';

import { helperWait, logLine } from '../../src/tool-helper.js';
import { kVaultDescription } from '../../src/vault.js';
import { kRegistryDescription } from '../../src/registry.js';
import { kConfigDescription } from '../../src/config.js';

void test('a helper call logs its helper, action and exit, never an argument', () => {
    assert.equal(logLine('/srv/nexus-secrets', { action: 'exec', name: 'hunter2-job' }, 0), 'nexus-mcp: nexus-secrets exec exit 0');
    assert.equal(logLine('/srv/nexus-config', { action: 'machine set' }, 3), 'nexus-mcp: nexus-config machine set exit 3');
    assert.equal(logLine('/srv/h', { action: 'rm -rf /; $(x)' }, 'SIGTERM'), 'nexus-mcp: h - exit SIGTERM');
    assert.equal(logLine('/srv/h', undefined, 1), 'nexus-mcp: h - exit 1');
});

void test('a command run through a helper gets its own wait, and secrets exec says what it redacts and who may run it', () => {
    assert.equal(helperWait('/srv/nexus-secrets', 'exec'), 615);
    assert.equal(helperWait('/srv/nexus-secrets', 'registry'), 615);
    assert.equal(helperWait('/srv/nexus-reserve', 'run'), 10815);
    assert.equal(helperWait('/srv/nexus-secrets', 'names'), 15);
    assert.equal(helperWait('/srv/nexus-sprint', 'take'), 615);
    assert.equal(helperWait('/srv/nexus-sprint', 'stream add'), 615);
    assert.equal(helperWait('/srv/nexus-cairn', 'exec'), 15);
    assert.match(kVaultDescription, /replaced by its name/u);
    assert.match(kVaultDescription, /secrets\.exec capability: the admin AI has it/u);
});

void test('the registry tool says it is nova-config and records writes under the AI', () => {
    assert.match(kRegistryDescription, /^nova-config: /u);
    assert.match(kRegistryDescription, /recorded under your name/u);
    assert.match(kRegistryDescription, /needs the admin mark or the registry\.<kind>\.<op> capability/u);
    // Two stores: each tool says which it reads, so a 0-row list in one is not taken for the other's answer.
    assert.match(kRegistryDescription, /nexus_config is another store/u);
    assert.match(kConfigDescription, /^This Nexus server's own fleet records \(fleet-config/u);
    assert.match(kConfigDescription, /not the fleet's registry/u);
});
