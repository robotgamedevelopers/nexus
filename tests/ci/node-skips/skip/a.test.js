// Planted for .github/node-tests.sh --selftest: one test passes, one is skipped, so the run must fail.
const test = require('node:test');
test('passes', () => {});
test('skipped', {skip: true}, () => {});
