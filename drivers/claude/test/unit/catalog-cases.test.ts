// The same clock and session starts as drivers/rpc/test_refresh_catalog.py.
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { mkdtemp, rm, writeFile } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { test } from 'node:test';
import { catalogAccount, readAccountCatalog, refreshGeneration, sessionModel } from '../../src/discovery.js';

interface Case {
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
            return Promise.resolve([{ value: 'original' }]);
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
        const captured = refreshGeneration(root);
        if (spec.update === 'during') await writeFile(marker, 'next');
        assert.equal(await sessionModel(root, account, captured, list, () => now), 'original');
        const entry = JSON.parse(readAccountCatalog(folder) ?? '{}') as {checked: number};
        assert.equal(entry.checked, spec.refresh ? now : 100_000);
        assert.equal(calls, spec.refresh ? 2 : 1);
    });
}
