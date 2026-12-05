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
