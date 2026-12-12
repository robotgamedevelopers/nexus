// The same clock and session starts as drivers/rpc/test_refresh_catalog.py.
import assert from 'node:assert/strict';
import { readFileSync, writeFileSync } from 'node:fs';
import { mkdtemp, rm, writeFile } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { test } from 'node:test';
import { catalogAccount, readAccountCatalog, sessionModel, startWithCatalog } from '../../src/discovery.js';

interface Case {
    failed?: boolean; sessions?: number;
    name: string; age: number; otherAccount?: boolean; oldFormat?: boolean; update?: 'before' | 'during'; refresh: boolean;
}
const corpus = JSON.parse(readFileSync(new URL('../../../../../tests/driver/catalog_cases.json', import.meta.url), 'utf8')) as {cases: Case[]};

for (const spec of corpus.cases) {
    void test('catalog refresh: ' + spec.name, async t => {
        const root = await mkdtemp(join(tmpdir(), 'claude-catalog-'));
        t.after(() => rm(root, { recursive: true, force: true }));
        let now = 100_000;
        let calls = 0;
        const list = () => {
            calls++;
            return Promise.resolve(spec.failed && calls > 1 ? [] : [{ value: 'original' }]);
        };
        await sessionModel(root, 'one', '', list, () => now);
        const account = spec.otherAccount ? 'two' : 'one';
        const folder = catalogAccount(root, account);
        if (spec.oldFormat) {
            const entry = JSON.parse(readAccountCatalog(folder) ?? '{}') as {format?: number};
            delete entry.format;
            await writeFile(join(folder, 'claude.json'), JSON.stringify(entry));
        }
        now += spec.age * 1000;
        const marker = join(root, 'refresh-generation');
        if (spec.update === 'before') await writeFile(marker, 'next');
        for (let i = 0; i < (spec.sessions ?? 1); i++) {
            const stream = startWithCatalog(root, account, {}, model => {
                assert.equal(model, spec.otherAccount ? undefined : 'original');
                if (spec.update === 'during') writeFileSync(marker, 'next');
                return { supportedModels: list, setModel: () => Promise.resolve() };
            }, () => now);
            await stream.refreshCatalog();
        }
        const entry = JSON.parse(readAccountCatalog(folder) ?? '{}') as {checked: number};
        assert.equal(entry.checked, spec.refresh ? now : 100_000);
        assert.equal(calls, spec.refresh || spec.failed ? 2 : 1);
        if (spec.failed) assert.equal((JSON.parse(readAccountCatalog(folder) ?? '{}') as {order: string[]}).order[0], 'original');
    });
}

// A post-launch setModel is visible in a resumed Claude conversation as if the person typed /model.
for (const prior of ['cold', 'reordered'] as const) {
    void test('handover refreshes the ' + prior + ' catalog without switching the resumed session', async t => {
        const root = await mkdtemp(join(tmpdir(), 'claude-resume-'));
        t.after(() => rm(root, {recursive: true, force: true}));
        if (prior === 'reordered') {
            await sessionModel(root, 'one', '', () => Promise.resolve([{value: 'sonnet'}]), () => 1);
        }
        const changes: (string | undefined)[] = [];
        const stream = startWithCatalog(root, 'one', {resume: 'saved'}, model => {
            assert.equal(model, prior === 'cold' ? undefined : 'sonnet');
            return {
                supportedModels: () => Promise.resolve([{value: 'opus'}, {value: 'sonnet'}]),
                setModel: (next?: string) => { changes.push(next); return Promise.resolve(); },
            };
        }, () => 86400_001);
        await stream.refreshCatalog();
        const saved = JSON.parse(readAccountCatalog(catalogAccount(root, 'one')) ?? '{}') as {order: string[]};
        assert.deepEqual(saved.order, ['opus', 'sonnet']);
        assert.deepEqual(changes, []);
        await stream.setModel('sonnet');  // a real selection still goes through
        assert.deepEqual(changes, ['sonnet']);
    });
}
