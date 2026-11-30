// The server log's line for a helper call (src/tool-helper.ts): the helper and its action, never an argument's value.

import assert from 'node:assert/strict';
import { test } from 'node:test';

import { logLine } from '../../src/tool-helper.js';

void test('a helper call logs its helper, action and exit, never an argument', () => {
    assert.equal(logLine('/srv/nexus-secrets', { action: 'exec', name: 'hunter2-job' }, 0), 'nexus-mcp: nexus-secrets exec exit 0');
    assert.equal(logLine('/srv/nexus-config', { action: 'machine set' }, 3), 'nexus-mcp: nexus-config machine set exit 3');
    assert.equal(logLine('/srv/h', { action: 'rm -rf /; $(x)' }, 'SIGTERM'), 'nexus-mcp: h - exit SIGTERM');
    assert.equal(logLine('/srv/h', undefined, 1), 'nexus-mcp: h - exit 1');
});
