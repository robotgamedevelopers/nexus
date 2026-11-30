// Planted for .github/node-tests.sh --selftest: one test fails.
const test = require('node:test');
test('fails', () => { throw new Error('planted'); });
