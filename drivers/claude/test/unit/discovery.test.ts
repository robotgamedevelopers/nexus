import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import { once } from 'node:events';
import { mkdir, mkdtemp, readdir, readFile, rm, writeFile } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { test } from 'node:test';
import { setTimeout as delay } from 'node:timers/promises';
import { sdkModel } from '../../src/catalog.js';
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
// its 1M-context variant, "claude-fable-5-2[1m]". It was dropped from the catalog for its brackets, so neither the model
// picker nor `/model fable` could reach Fable. The catalog names it `fable`, as opus, sonnet and haiku are named, and
// keeps the SDK value in `values` for the driver alone; nothing a person reads (order, models, resolved) holds a "[".
const efforts = ['low', 'medium', 'high', 'xhigh', 'max'] as const;
const sdkRows = [
    { value: 'default', resolvedModel: 'claude-opus-5-5', displayName: 'Default (recommended)', description: 'Opus 5.5', supportedEffortLevels: [...efforts] },
    { value: 'opus', resolvedModel: 'claude-opus-5-5', displayName: 'Opus', description: 'Opus 5.5', supportedEffortLevels: [...efforts] },
    { value: 'claude-fable-5-2[1m]', resolvedModel: 'claude-fable-5-2', displayName: 'Fable', description: 'Fable 5.2 with 1M context', supportedEffortLevels: [...efforts] },
    { value: 'sonnet', resolvedModel: 'claude-sonnet-5-5', displayName: 'Sonnet', description: 'Sonnet 5.5', supportedEffortLevels: [...efforts] },
    { value: 'haiku', resolvedModel: 'claude-haiku-5-5', displayName: 'Haiku', description: 'Haiku 5.5', supportedEffortLevels: [...efforts] },
];
interface Written { order: string[]; models: Record<string, string[]>; resolved: Record<string, string>; values?: Record<string, string>; labels?: Record<string, string> }
// Every name and text a person can be shown from a catalog: its order, models and efforts, resolved ids and labels.
function shown(c: Written): string[] {
    return [...c.order, ...Object.entries(c.models).flat(2), ...Object.entries(c.resolved).flat(),
        ...Object.entries(c.labels ?? {}).flat()];
}

void test('Claude discovery keeps Fable as `fable`, its SDK value the driver\'s alone', async t => {
    const root = await mkdtemp(join(tmpdir(), 'claude-discovery-'));
    t.after(() => rm(root, { recursive: true, force: true }));
    assert.equal(await sessionModel(root, 'one', refreshGeneration(root), () => Promise.resolve(sdkRows), () => 1), 'opus');
    const text = readAccountCatalog(catalogAccount(root, 'one'));
    const written = JSON.parse(text ?? '{}') as Written;
    assert.deepEqual(written.order, ['opus', 'fable', 'sonnet', 'haiku']);
    assert.deepEqual(written.models['fable'], [...efforts]);
    assert.equal(written.resolved['fable'], 'claude-fable-5-2');
    assert.deepEqual(written.values, { fable: 'claude-fable-5-2[1m]' });
    assert.equal(written.labels, undefined);     // one Fable: its plain name, no context shown
    assert.deepEqual(shown(written).filter(text => text.includes('[')), []);
    // `/model fable` reaches Claude as the SDK value, at the start and on a switch.
    assert.equal(sdkModel('fable', text), 'claude-fable-5-2[1m]');
    assert.equal(sdkModel('opus', text), 'opus');
    // The server-wide copy carries it too.
    const shared = JSON.parse(await readFile(join(root, 'claude.json'), 'utf8')) as Written;
    assert.deepEqual(shared.order, ['opus', 'fable', 'sonnet', 'haiku']);
});

// A catalog an older driver wrote stays until a driver that names rows the same way writes it again (2026-12-08): the
// accounts discovered on the morning of 2026-12-07 kept a catalog with no fable, written before Fable's row was kept,
// and the picker on them showed only sonnet, opus and haiku for a day after the driver that keeps it was running.
void test('Claude discovery refreshes a catalog an older driver wrote, however young', async t => {
    const root = await mkdtemp(join(tmpdir(), 'claude-discovery-'));
    t.after(() => rm(root, { recursive: true, force: true }));
    const folder = catalogAccount(root, 'one');
    await mkdir(folder, { recursive: true });
    // The account catalog as that driver wrote it, checked an hour before this start.
    const old = { order: ['sonnet', 'opus', 'haiku'], models: { sonnet: [...efforts], opus: [...efforts], haiku: [...efforts] },
        resolved: { sonnet: 'claude-sonnet-5-5', opus: 'claude-opus-5-5', haiku: 'claude-haiku-5-5' },
        checked: 1, generation: '' };
    await writeFile(join(folder, 'claude.json'), JSON.stringify(old));
    let calls = 0;
    const start = () => sessionModel(root, 'one', refreshGeneration(root), () => { calls++; return Promise.resolve(sdkRows); },
        () => 1 + 3600_000);
    assert.equal(await start(), 'opus');
    assert.equal(calls, 1);
    const written = JSON.parse(readAccountCatalog(folder) ?? '{}') as Written;
    assert.deepEqual(written.order, ['opus', 'fable', 'sonnet', 'haiku']);
    // What this driver wrote is kept for the day.
    assert.equal(await start(), 'opus');
    assert.equal(calls, 1);
});

// Two Fables of the newest version told apart only by their context (Glenn, 2026-12-07: "only if there are multiple
// fable choices at the most recent version with different contexts"): each is labelled with its context, and `fable`
// is the largest context's key.
void test('Claude discovery labels rows of one version by context only when there are several', async t => {
    const root = await mkdtemp(join(tmpdir(), 'claude-discovery-'));
    t.after(() => rm(root, { recursive: true, force: true }));
    const rows = [...sdkRows.slice(0, 2),
        { value: 'claude-fable-5-2', resolvedModel: 'claude-fable-5-2', displayName: 'Fable', description: 'Fable 5.2', supportedEffortLevels: [...efforts] },
        ...sdkRows.slice(2),
        { value: 'claude-fable-5-1[1m]', resolvedModel: 'claude-fable-5-1', displayName: 'Fable 5.1', description: 'Fable 5.1 with 1M context' }];
    await sessionModel(root, 'one', refreshGeneration(root), () => Promise.resolve(rows), () => 1);
    const text = readAccountCatalog(catalogAccount(root, 'one'));
    const written = JSON.parse(text ?? '{}') as Written;
    // The older Fable has no free key (its family's is the newest's, its display name is no clean name, and its
    // family and context "fable-1m" is free): it is `fable-1m`.
    assert.deepEqual(written.order, ['opus', 'claude-fable-5-2', 'fable', 'sonnet', 'haiku', 'fable-1m']);
    assert.deepEqual(written.labels, { 'claude-fable-5-2': 'fable (standard)', fable: 'fable (1M)' });
    assert.deepEqual(written.values, { fable: 'claude-fable-5-2[1m]', 'fable-1m': 'claude-fable-5-1[1m]' });
    assert.equal(sdkModel('fable', text), 'claude-fable-5-2[1m]');
    assert.equal(sdkModel('claude-fable-5-2', text), 'claude-fable-5-2');
    assert.deepEqual(shown(written).filter(text => text.includes('[')), []);
});

void test('Claude discovery refuses a model value that could break out of its name', async t => {
    const root = await mkdtemp(join(tmpdir(), 'claude-discovery-'));
    t.after(() => rm(root, { recursive: true, force: true }));
    const rows = [{ value: 'opus' }, { value: 'evil[1m]; rm -rf ~' }, { value: 'x[$(id)]', resolvedModel: 'claude-x-1' },
        { value: 'a b' }, { value: 'y[1m]', displayName: 'Bad Name' }, { value: 'ok', resolvedModel: 'bad target' },
        { value: 'opus2', supportedEffortLevels: ['high', 'high[1m]'] }];
    await sessionModel(root, 'one', refreshGeneration(root), () => Promise.resolve(rows), () => 1);
    const written = JSON.parse(readAccountCatalog(catalogAccount(root, 'one')) ?? '{}') as Written;
    assert.deepEqual(written.order, ['opus', 'ok', 'opus2']);
    assert.deepEqual(written.resolved, {});
    assert.equal(written.values, undefined);
    assert.deepEqual(written.models['opus2'], ['high']);
});

// Claude Code updated to a version that knows a new model (Opus 5.6, 2026-12-22): the catalog the old version wrote,
// minutes old and of the current generation, is rediscovered at the next start on the new version, not a day later;
// a start on the version that wrote it, or on one that does not say its version, keeps it for the day.
void test('Claude discovery runs again at a start on another Claude Code version, and only then', async t => {
    const root = await mkdtemp(join(tmpdir(), 'claude-discovery-'));
    t.after(() => rm(root, { recursive: true, force: true }));
    const folder = catalogAccount(root, 'one');
    let now = 1;
    let calls = 0;
    let lists = [{ value: 'opus', resolvedModel: 'claude-opus-5-5' }];
    const start = (version: string | undefined) => sessionModel(root, 'one', refreshGeneration(root), () => {
        calls++;
        return Promise.resolve(lists);
    }, () => now, () => Promise.resolve(version));
    const stamp = () => JSON.parse(readAccountCatalog(folder) ?? '{}') as {claude?: string; resolved: Record<string, string>};
    assert.equal(await start('2.1.322'), 'opus');
    assert.equal(calls, 1);
    assert.equal(stamp().claude, '2.1.322');
    now += 60_000;
    assert.equal(await start('2.1.322'), 'opus');
    assert.equal(await start(undefined), 'opus');
    assert.equal(calls, 1);
    // A /update typed before the install landed: the generation moves, the old Claude Code writes the old list.
    await writeFile(join(root, 'refresh-generation'), 'updated\n');
    assert.equal(await start('2.1.322'), 'opus');
    assert.equal(calls, 2);
    // The install lands: the next start, on the new version, lists the new model at once.
    lists = [{ value: 'opus', resolvedModel: 'claude-opus-5-6' }];
    now += 60_000;
    assert.equal(await start('2.1.330'), 'opus');
    assert.equal(calls, 3);
    assert.deepEqual(stamp(), { ...stamp(), claude: '2.1.330', resolved: { opus: 'claude-opus-5-6' } });
    assert.equal(await start('2.1.330'), 'opus');
    assert.equal(calls, 3);
    // A version that cannot be read (initializationResult failed) is not a change.
    assert.equal(await sessionModel(root, 'one', refreshGeneration(root), () => { calls++; return Promise.resolve(lists); },
        () => now, () => Promise.reject(new Error('no initialize'))), 'opus');
    assert.equal(calls, 3);
});

void test('a catalog written before catalogs were stamped with the Claude Code version is rediscovered once', async t => {
    const root = await mkdtemp(join(tmpdir(), 'claude-discovery-'));
    t.after(() => rm(root, { recursive: true, force: true }));
    let calls = 0;
    const start = (version?: string) => sessionModel(root, 'one', refreshGeneration(root), () => {
        calls++;
        return Promise.resolve([{ value: 'opus' }]);
    }, () => 1, () => Promise.resolve(version));
    await start();
    assert.equal(calls, 1);
    assert.equal((JSON.parse(readAccountCatalog(catalogAccount(root, 'one')) ?? '{}') as {claude?: string}).claude, undefined);
    await start('2.1.330');
    await start('2.1.330');
    assert.equal(calls, 2);
});
