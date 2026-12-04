// Unit tests of the reset time read from Claude's rate-limit words (src/reset_text.ts): the time now and the zone are
// arguments, so no clock, no network.

import assert from 'node:assert/strict';
import { test } from 'node:test';

import { resetFromText } from '../../src/reset_text.js';

const utc = (y: number, mo: number, d: number, h: number, mi = 0): number => Date.UTC(y, mo - 1, d, h, mi) / 1000;
const ny = 'America/New_York';

void test('the reset Claude names with a date and a zone is that wall time in that zone', () => {
    const now = Date.UTC(2026, 11, 1, 15);
    assert.equal(resetFromText('You\'ve hit your weekly limit · resets Dec 3 at 12am (America/New_York)', now, 'UTC'),
        utc(2026, 12, 3, 5));
    assert.equal(resetFromText('resets Dec 5 at 4am (America/New_York)', now, 'UTC'), utc(2026, 12, 5, 9));
    assert.equal(resetFromText('resets Dec 3, 4:30pm (Europe/London)', now, ny), utc(2026, 12, 3, 16, 30));
    assert.equal(resetFromText('resets December 3 at 12pm (Asia/Tokyo)', now, ny), utc(2026, 12, 3, 3));
    assert.equal(resetFromText('resets Sept 3 at 1am', Date.UTC(2026, 7, 30), 'UTC'), utc(2026, 9, 3, 1));
});

void test('a time with no zone is read in the zone given', () => {
    const now = Date.UTC(2026, 11, 1, 15);
    assert.equal(resetFromText('resets Dec 3 at 12am', now, ny), utc(2026, 12, 3, 5));
    assert.equal(resetFromText('resets Dec 3 at 12am', now, 'UTC'), utc(2026, 12, 3, 0));
});

void test('an hour with no date is the next time the clock of its zone reads it', () => {
    const now = Date.UTC(2026, 11, 1, 15);     // 10 am in New York
    assert.equal(resetFromText('5-hour limit reached ∙ resets 3pm (America/New_York)', now, 'UTC'), utc(2026, 12, 1, 20));
    assert.equal(resetFromText('resets 9am (America/New_York)', now, 'UTC'), utc(2026, 12, 2, 14));
});

void test('across New Year the year is the one that puts the reset just ahead', () => {
    // 30 December: "Jan 2" is in the coming year.
    assert.equal(resetFromText('resets Jan 2 at 4am (America/New_York)', Date.UTC(2026, 11, 30, 12), 'UTC'),
        utc(2027, 1, 2, 9));
    // Just past midnight UTC on 1 January, still 31 December in New York: "Dec 31 at 11pm" is this New York year's.
    assert.equal(resetFromText('resets Dec 31 at 11pm (America/New_York)', Date.UTC(2027, 0, 1, 3), 'UTC'),
        utc(2027, 1, 1, 4));
    // 1 January: a time named for 31 December just passed is still that day, never a year later.
    assert.equal(resetFromText('resets Dec 31 at 11pm (UTC)', Date.UTC(2027, 0, 1, 2), ny), utc(2026, 12, 31, 23));
    // An hour with no date on New Year's Eve rolls into the new year.
    assert.equal(resetFromText('resets 1am (UTC)', Date.UTC(2026, 11, 31, 23), ny), utc(2027, 1, 1, 1));
});

void test('across a daylight-saving change the offset is the one in force at the reset', () => {
    // New York leaves daylight time on 1 November 2026: 31 October is EDT (UTC-4), 2 November is EST (UTC-5).
    const now = Date.UTC(2026, 9, 30, 12);
    assert.equal(resetFromText('resets Oct 31 at 12am (America/New_York)', now, 'UTC'), utc(2026, 10, 31, 4));
    assert.equal(resetFromText('resets Nov 2 at 12am (America/New_York)', now, 'UTC'), utc(2026, 11, 2, 5));
    // Late on 31 October (EDT), "5pm" is the next day's, already EST.
    assert.equal(resetFromText('resets 5pm (America/New_York)', Date.UTC(2026, 10, 1, 3), 'UTC'), utc(2026, 11, 1, 22));
    // Into daylight time in spring, 8 March 2026: 3 am EDT.
    assert.equal(resetFromText('resets Mar 8 at 3am (America/New_York)', Date.UTC(2026, 2, 7), 'UTC'),
        utc(2026, 3, 8, 7));
});

void test('a text it cannot read with certainty is no reset time', () => {
    const now = Date.UTC(2026, 11, 1, 15);
    for (const said of [
        'You\'ve hit your weekly limit',
        'resets soon',
        'resets Foo 3 at 12am',
        'resets Dec 3 at 13am',
        'resets Dec 3 at 0am',
        'resets Dec 3 at 12:61am',
        'resets Dec 32 at 12am',
        'resets Feb 30 at 12am',
        'resets Dec 3 at 12am (Mars/Olympus_Mons)',
        'resets Jun 3 at 12am',             // half a year off: a misreading, no limit window is that long
        'resets Nov 20 at 12am',            // eleven days ago
    ]) {
        assert.equal(resetFromText(said, now, ny), undefined, said);
    }
    assert.equal(resetFromText('resets Dec 3 at 12am', Number.NaN, ny), undefined);
    assert.equal(resetFromText('resets Dec 3 at 12am', now, 'Not/AZone'), undefined);
});
