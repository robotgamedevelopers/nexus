import assert from 'node:assert/strict';
import { test } from 'node:test';

import { readQuotaRules } from '../../src/quota.js';

void test('a missing quota file tells the operator what to install', () => {
    assert.throws(() => readQuotaRules(() => { throw new Error('missing'); }), /Cannot read quota.json.*Reinstall/);
});

void test('the driver rejects malformed tables before the first quota observation', () => {
    const account = { type: 'five_hour', minutes: 300 };
    const row = { windows: [account], modelLimitPattern: 'model', accountLimitPattern: 'plan' };
    const wrap = (claude: unknown) => JSON.stringify({ harnesses: { claude } });
    for (const raw of ['{', '{}', wrap({}), wrap({ ...row, windows: [] }),
        wrap({ ...row, windows: [account, account] }), wrap({ ...row, windows: [{ ...account, minutes: 0 }] }),
        wrap({ ...row, windows: [{ type: 'unknown', minutes: 10 }] }), wrap({ ...row, modelLimitPattern: '[' }),
        wrap({ ...row, accountLimitPattern: '' })]) {
        assert.throws(() => readQuotaRules(() => raw), /Invalid quota.json.*Claude/, raw);
    }
    assert.ok(readQuotaRules(() => wrap(row)).accountLimit.test('Plan'));
    assert.equal(readQuotaRules().windows.length, 3);
});
