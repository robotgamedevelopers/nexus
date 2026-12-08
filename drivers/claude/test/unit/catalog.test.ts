// Unit tests of catalog.ts: the model a session on Claude's default starts on, given at the start, so that a driver
// started again sets no model after its start (which Claude shows as the person's /model).

import assert from 'node:assert/strict';
import { test } from 'node:test';

import { catalogKey, contextSize, familyOf, firstCatalogModel, kModelName, kSdkValue, modelAfterStart, onDefault, sdkModel, startModel,
    withSdkModels } from '../../src/catalog.js';

const catalog = JSON.stringify({ order: ['sonnet', 'opus'], models: { sonnet: [], opus: [] }, resolved: {} });

void test('the session on the default is the one without a model', () => {
    assert.equal(onDefault(undefined), true);
    assert.equal(onDefault(''), true);
    assert.equal(onDefault('default'), true);
    assert.equal(onDefault('opus'), false);
});

void test('the first model of a catalog, or none', () => {
    assert.equal(firstCatalogModel(catalog), 'sonnet');
    assert.equal(firstCatalogModel(undefined), undefined);
    assert.equal(firstCatalogModel('not json'), undefined);
    assert.equal(firstCatalogModel('{"order":[]}'), undefined);
    assert.equal(firstCatalogModel('{"order":["default"]}'), undefined);
    assert.equal(firstCatalogModel('{"order":["-bad"]}'), undefined);
    assert.equal(firstCatalogModel('{"order":[7]}'), undefined);
});

void test('a session with a model starts on it, and nothing is set after the start', () => {
    assert.equal(startModel('opus', catalog), 'opus');
    assert.equal(modelAfterStart('opus', 'opus', ['sonnet', 'opus']), undefined);
});

void test('a session on the default starts on the catalog it knows, and sets nothing after unless that changed', () => {
    assert.equal(startModel(undefined, catalog), 'sonnet');
    assert.equal(startModel('default', catalog), 'sonnet');
    assert.equal(modelAfterStart(undefined, 'sonnet', ['sonnet', 'opus']), undefined);
    // The catalog's first changed since it was written: the new first is set, once.
    assert.equal(modelAfterStart(undefined, 'sonnet', ['opus', 'sonnet']), 'opus');
    // No catalog known yet (the first start ever): the default start, then the first model.
    assert.equal(startModel(undefined, undefined), undefined);
    assert.equal(modelAfterStart(undefined, undefined, ['sonnet']), 'sonnet');
    assert.equal(modelAfterStart(undefined, undefined, []), undefined);
});

// supportedModels() gives Fable as "claude-fable-5-2[1m]", its 1M-context variant. That value is no catalog name and is
// never shown: the catalog names the row by a clean key, the family of the id it resolves to, and only the driver turns
// the key back into the value it gives Claude. Every name outside the driver keeps the strict rule.
void test('a model name is a plain identifier; the bracketed SDK value is the driver\'s alone', () => {
    for (const name of ['claude-fable-5-2[1m]', 'a[1m]', 'a b', 'a;b', '-opus']) assert.equal(kModelName.test(name), false, name);
    for (const name of ['fable', 'claude-opus-5-5', 'a/b:c.d_e-f']) assert.equal(kModelName.test(name), true, name);
    for (const value of ['claude-fable-5-2[1m]', 'opus[200k]']) assert.equal(kSdkValue.test(value), true, value);
    for (const value of ['claude-fable-5-2', 'claude-fable-5-2[]', 'claude-fable-5-2[1m', 'claude-fable[1m]-5', '[1m]',
        'a[1m][2m]', 'a[1 m]', 'a[$(x)]', 'a[1m];b', 'a b[1m]', 'a[[1m]]', 'a[' + 'x'.repeat(17) + ']', 'x'.repeat(125) + '[1m]'])
        assert.equal(kSdkValue.test(value), false, JSON.stringify(value));
});

void test('a row whose value is no clean name is keyed by its family, its display name, or its family and context', () => {
    const fable = { value: 'claude-fable-5-2[1m]', resolvedModel: 'claude-fable-5-2', displayName: 'Fable' };
    assert.equal(catalogKey(fable, new Set(['opus'])), 'fable');
    assert.equal(catalogKey({ value: fable.value, displayName: 'Fable' }, new Set()), 'fable');
    assert.equal(catalogKey(fable, new Set(['fable'])), 'fable-1m');
    assert.equal(catalogKey(fable, new Set(['fable', 'fable-1m'])), undefined);
    assert.equal(catalogKey({ value: 'claude-fable-5-2[1m]', displayName: 'Fable 5.2' }, new Set()), undefined);
    assert.equal(catalogKey({ value: 'a[$(id)]', resolvedModel: 'claude-a-1' }, new Set()), undefined);
    assert.equal(catalogKey({ value: 'opus', resolvedModel: 'claude-opus-5-5' }, new Set()), undefined);
    assert.equal(familyOf('claude-fable-5-2'), 'fable');
    assert.equal(familyOf('claude-3-5-sonnet-20241022'), 'sonnet');
    assert.equal(contextSize('claude-fable-5-2[1m]'), 1_000_000);
    assert.equal(contextSize('claude-fable-5-2[200k]'), 200_000);
    assert.equal(contextSize('claude-fable-5-2'), 0);
});

void test('the driver gives Claude the SDK value a catalog name maps to, at the start and on a switch', async () => {
    const catalog = JSON.stringify({ order: ['opus', 'fable'], models: { opus: [], fable: [] },
        values: { fable: 'claude-fable-5-2[1m]', bad: 'x; rm -rf ~' } });
    assert.equal(sdkModel('fable', catalog), 'claude-fable-5-2[1m]');
    assert.equal(sdkModel('opus', catalog), 'opus');
    assert.equal(sdkModel('bad', catalog), 'bad');
    assert.equal(sdkModel('fable', undefined), 'fable');
    assert.equal(sdkModel('fable', 'not json'), 'fable');
    const given: (string | undefined)[] = [];
    const harness = withSdkModels({ setModel: (model?: string) => { given.push(model); return Promise.resolve(); } }, () => catalog);
    await harness.setModel('fable');
    await harness.setModel('opus');
    await harness.setModel(undefined);
    assert.deepEqual(given, ['claude-fable-5-2[1m]', 'opus', undefined]);
});
