// Unit tests of catalog.ts: the model a session on Claude's default starts on, given at the start, so that a driver
// started again sets no model after its start (which Claude shows as the person's /model).

import assert from 'node:assert/strict';
import { test } from 'node:test';

import { firstCatalogModel, modelAfterStart, onDefault, startModel } from '../../src/catalog.js';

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
