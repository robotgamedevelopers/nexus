import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import { once } from 'node:events';
import { mkdtemp, readdir, readFile, rm, writeFile } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { test } from 'node:test';
import { setTimeout as delay } from 'node:timers/promises';
import { catalogAccount, readAccountCatalog, refreshGeneration, sessionModel } from '../../src/discovery.js';

void test('one Claude model query per account/day, including concurrent starts and a global update', async t => {
    const root = await mkdtemp(join(tmpdir(), 'claude-discovery-'));
    t.after(() => rm(root, { recursive: true, force: true }));
    let now = 1;
    let calls = 0;
    const refresh = (account = 'one') => sessionModel(root, account, refreshGeneration(root), () => {
        calls++;
        return Promise.resolve([{ value: 'model-' + String(calls), supportedEffortLevels: ['high'] }]);
    }, () => now);
    assert.deepEqual(await Promise.all([refresh(), refresh()]), ['model-1', 'model-1']);
    assert.equal(await refresh('two'), 'model-2');
    now += 86400_000 - 1;
    assert.equal(await refresh(), 'model-1');
    now++;
    assert.equal(await refresh(), 'model-3');
    await writeFile(join(root, 'refresh-generation'), 'updated\n');
    assert.equal(await refresh(), 'model-4');
    assert.equal(await refresh('two'), 'model-5');
    assert.equal(calls, 5);
    assert.equal((JSON.parse(await readFile(join(root, 'claude.json'), 'utf8')) as {account: string}).account, 'two');
});

void test('failed or superseded Claude discovery preserves the last good result and the next start retries', async t => {
    const root = await mkdtemp(join(tmpdir(), 'claude-discovery-'));
    t.after(() => rm(root, { recursive: true, force: true }));
    const generation = join(root, 'refresh-generation');
    const folder = catalogAccount(root, 'one');
    const refresh = (list: () => Promise<{value: string}[]>) => sessionModel(root, 'one', refreshGeneration(root), list);
    assert.equal(await refresh(() => Promise.resolve([{ value: 'old' }])), 'old');
    const before = readAccountCatalog(folder);
    await writeFile(generation, 'second');
    await assert.rejects(refresh(() => Promise.reject(new Error('unavailable'))));
    assert.equal(await refresh(() => Promise.resolve([])), 'old');
    assert.equal(await refresh(async () => {
        await writeFile(generation, 'third');
        return [{ value: 'outdated' }];
    }), 'old');
    assert.equal(readAccountCatalog(folder), before);
    assert.equal(await refresh(() => Promise.resolve([{ value: 'new' }])), 'new');
});

void test('another Claude process can finish discovery after the lock holder dies', { timeout: 10_000 }, async t => {
    const root = await mkdtemp(join(tmpdir(), 'claude-lock-'));
    t.after(() => rm(root, { recursive: true, force: true }));
    const folder = catalogAccount(root, 'one');
    const lock = new URL('../../src/catalog-lock.js', import.meta.url).href;
    const proc = spawn(process.execPath, ['--input-type=module', '-e',
        'const {lockCatalog} = await import(process.argv[1]); await lockCatalog(process.argv[2]);'
        + 'console.log("ready"); setInterval(() => {}, 1000);', lock, folder],
    { stdio: ['ignore', 'pipe', 'ignore'] });
    t.after(() => { proc.kill('SIGKILL'); });
    await once(proc.stdout, 'data');
    const dir = join(folder, 'claude-locks');
    let calls = 0;
    const result = sessionModel(root, 'one', '', () => {
        calls++;
        return Promise.resolve([{ value: 'recovered' }]);
    });
    while ((await readdir(dir)).length < 2) await delay(10);
    assert.equal(calls, 0);
    proc.kill('SIGKILL');
    assert.equal(await result, 'recovered');
    assert.deepEqual(await readdir(dir), []);
});

// The rows supportedModels() gives on a Claude subscription with Fable (Agent SDK 0.3.322, 2026-12-07): Fable's row is
// its 1M-context variant, "claude-fable-5-2[1m]". It was dropped from the catalog for its brackets, so neither the
// model picker nor `/model fable` could reach Fable. Every row but "default" is kept, in the SDK's order, under the
// value Claude takes for --model and setModel, with what it resolves to.
void test('Claude discovery keeps Fable, whose value carries the [1m] suffix', async t => {
    const root = await mkdtemp(join(tmpdir(), 'claude-discovery-'));
    t.after(() => rm(root, { recursive: true, force: true }));
    const efforts = ['low', 'medium', 'high', 'xhigh', 'max'] as const;
    const rows = [
        { value: 'default', resolvedModel: 'claude-opus-5-5', displayName: 'Default (recommended)', description: 'Opus 5.5', supportedEffortLevels: [...efforts] },
        { value: 'opus', resolvedModel: 'claude-opus-5-5', displayName: 'Opus', description: 'Opus 5.5', supportedEffortLevels: [...efforts] },
        { value: 'claude-fable-5-2[1m]', resolvedModel: 'claude-fable-5-2', displayName: 'Fable', description: 'Fable 5.2 with 1M context', supportedEffortLevels: [...efforts] },
        { value: 'sonnet', resolvedModel: 'claude-sonnet-5-5', displayName: 'Sonnet', description: 'Sonnet 5.5', supportedEffortLevels: [...efforts] },
        { value: 'haiku', resolvedModel: 'claude-haiku-5-5', displayName: 'Haiku', description: 'Haiku 5.5', supportedEffortLevels: [...efforts] },
    ];
    assert.equal(await sessionModel(root, 'one', refreshGeneration(root), () => Promise.resolve(rows), () => 1), 'opus');
    const written = JSON.parse(readAccountCatalog(catalogAccount(root, 'one')) ?? '{}') as
        { order: string[]; models: Record<string, string[]>; resolved: Record<string, string> };
    assert.deepEqual(written.order, ['opus', 'claude-fable-5-2[1m]', 'sonnet', 'haiku']);
    assert.deepEqual(written.models['claude-fable-5-2[1m]'], [...efforts]);
    assert.equal(written.resolved['claude-fable-5-2[1m]'], 'claude-fable-5-2');
    // The server-wide copy the window's picker reads carries it too.
    const shared = JSON.parse(await readFile(join(root, 'claude.json'), 'utf8')) as { order: string[] };
    assert.ok(shared.order.includes('claude-fable-5-2[1m]'));
});

void test('Claude discovery refuses a model value that could break out of its name', async t => {
    const root = await mkdtemp(join(tmpdir(), 'claude-discovery-'));
    t.after(() => rm(root, { recursive: true, force: true }));
    const rows = [{ value: 'opus' }, { value: 'evil[1m]; rm -rf ~' }, { value: 'x[$(id)]' }, { value: 'a b' },
        { value: 'ok', resolvedModel: 'bad target' }, { value: 'opus2', supportedEffortLevels: ['high', 'high[1m]'] }];
    await sessionModel(root, 'one', refreshGeneration(root), () => Promise.resolve(rows), () => 1);
    const written = JSON.parse(readAccountCatalog(catalogAccount(root, 'one')) ?? '{}') as
        { order: string[]; models: Record<string, string[]>; resolved: Record<string, string> };
    assert.deepEqual(written.order, ['opus', 'ok', 'opus2']);
    assert.deepEqual(written.resolved, {});
    assert.deepEqual(written.models['opus2'], ['high']);
});
