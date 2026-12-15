import assert from 'node:assert/strict';
import { test } from 'node:test';
import { checkProjectSettings } from '../../src/project-settings.js';

const owner = 501;
function meta(kind: 'dir' | 'file' | 'link', uid = owner, mode = 0o755, nlink = 1) {
    return {uid, mode, nlink, isDirectory: () => kind === 'dir', isFile: () => kind === 'file'};
}

const root = '/project';
const config = root + '/.claude';
const project = config + '/settings.json';
const local = config + '/settings.local.json';
const mcp = root + '/.mcp.json';
const directory = meta('dir');
const file = meta('file', owner, 0o644);

void test('a default or user-only start inspects no project paths', () => {
    const unexpected = () => assert.fail('unexpected lookup');
    assert.equal(checkProjectSettings(root, [], owner, unexpected), false);
    assert.equal(checkProjectSettings(root, ['user'], owner, unexpected), false);
});

void test('only selected settings are checked, including project MCP and the directory if present', () => {
    const seen: string[] = [];
    const inspect = (path: string) => {
        seen.push(path);
        return path === root || path === config ? directory : file;
    };
    assert.equal(checkProjectSettings(root, ['local'], owner, inspect), true);
    assert.deepEqual(seen.splice(0), [root, config, local, mcp]);
    assert.equal(checkProjectSettings(root, ['project'], owner, inspect), true);
    assert.deepEqual(seen.splice(0), [root, config, project, mcp]);
    assert.equal(checkProjectSettings(root, ['local', 'project'], owner, path => path === root ? directory : undefined), true);
});

void test('each start checks owner, permissions, file type and number of links anew', () => {
    const entries = new Map([[root, directory], [config, directory], [project, file], [local, file], [mcp, file]]);
    const start = () => checkProjectSettings(root, ['project', 'local'], owner, path => entries.get(path));
    for (const [path, original] of entries) {
        const kind = original.isDirectory() ? 'dir' : 'file';
        for (const bad of [meta(kind, 502), meta(kind, owner, 0o775), meta(kind, owner, 0o757),
            meta('link'), meta(kind === 'file' ? 'dir' : 'file'), ...(kind === 'file' ? [meta('file', owner, 0o600, 2)] : [])]) {
            assert.equal(start(), true);
            entries.set(path, bad);
            assert.throws(start, (e: unknown) => e instanceof Error && e.message.includes(path));
            entries.set(path, original);
        }
    }
});

void test('a linked settings directory ends inspection, and read errors refuse startup', () => {
    const seen: string[] = [];
    assert.throws(() => checkProjectSettings(root, ['local'], owner, path => {
        seen.push(path);
        return path === root ? directory : meta('link');
    }), /without links/);
    assert.deepEqual(seen, [root, config]);
    assert.throws(() => checkProjectSettings(root, ['project'], owner, () => { throw new Error('EIO'); }), /EIO/);
});
