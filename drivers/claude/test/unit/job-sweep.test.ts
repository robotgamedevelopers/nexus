// An automatic nexus_ssh job declaration is released once its job has finished, whether or not the AI waits on it
// (docs/coming-back.md "Jobs on other machines"; drivers/rpc/test_ssh_job_sweep.py holds the rpc driver to the same;
// models/StopGrey.tla FinishedReleased). A job still running or unknown, and one on a machine not reached, stays held.
// No real time or network: the ledger, the broker run and the sleep are seams.
import assert from 'node:assert/strict';
import { test } from 'node:test';

import { JobSweeper, jobEnded, kSweepEveryMs, kSweepLongestMs, kSweepMost, sweepSshJobs, type BrokerRun } from '../../src/broker.js';
import type { LedgerArgs, LedgerAsk } from '../../src/bus-sender.js';

const J1 = '1111111111111111', J2 = '2222222222222222', J3 = '3333333333333333', J4 = '4444444444444444';
const LISTING = '[nexus: your ledger]\nWhat you left running:\n' +
    `- own-1: nexus_ssh job ${J1} on space: cat x (declared 2026-12-09T15:00:57Z).\n` +
    `- own-2: nexus_ssh job ${J2} on space: sleep 9999 (declared 2026-12-09T15:04:00Z).\n` +
    '- own-3: Inky benchmark on macbook (declared 2026-12-09T15:05:00Z).\n' +
    `- own-4: nexus_ssh job ${J3} on hetzner1 (declared 2026-12-08T17:38:05Z).\n` +
    `- own-5: nexus_ssh job ${J4} on hetzner1: ls (declared 2026-12-08T17:39:05Z).\n`;

function fakeLedger(listing = LISTING): {ask: LedgerAsk; released: string[]} {
    const released: string[] = [];
    const ask: LedgerAsk = (args: LedgerArgs) => {
        if (args.action === 'list') return Promise.resolve({receipt: listing, error: ''});
        if (args.action === 'release') {
            released.push(args.id ?? '');
            return Promise.resolve({receipt: `Released ${args.id}`, error: ''});
        }
        return Promise.reject(new Error(`unexpected ${args.action}`));
    };
    return {ask, released};
}

void test('a sweep releases exactly the finished jobs and asks an unreached machine once', async () => {
    const {ask, released} = fakeLedger();
    const asked: string[] = [];
    const states: Record<string, boolean | null> = {[J1]: true, [J2]: false, [J3]: null, [J4]: true};
    const held = await sweepSshJobs(ask, (host, job) => { asked.push(`${host}/${job}`); return Promise.resolve(states[job] ?? null); });
    assert.deepEqual(released, ['own-1']);
    assert.equal(held, 3);
    assert.deepEqual(asked, [`space/${J1}`, `space/${J2}`, `hetzner1/${J3}`]);
});

void test('a ledger not read releases nothing and stops the loop', async () => {
    const ask: LedgerAsk = () => Promise.resolve({receipt: '', error: 'Ask from a live nexus session.'});
    assert.equal(await sweepSshJobs(ask, () => Promise.reject(new Error('not asked'))), null);
});

void test('a sweep is bounded to the ledger\'s most', async () => {
    let listing = '';
    for (let i = 1; i < 60; i++) listing += `- own-${i}: nexus_ssh job ${i.toString(16).padStart(16, '0')} on space (declared x).\n`;
    const {ask} = fakeLedger(listing);
    let asked = 0;
    await sweepSshJobs(ask, () => { asked++; return Promise.resolve(false); });
    assert.equal(asked, kSweepMost);
});

void test('a job\'s state is read from a wait of no seconds', async () => {
    const said = (jobState: string | undefined, isError = false): BrokerRun => (body) => {
        const call = JSON.parse(body) as {name: string; arguments: Record<string, unknown>};
        assert.equal(call.name, 'nexus_ssh');
        assert.deepEqual(call.arguments, {action: 'wait', host: 'space', job: J1, timeoutSeconds: 0});
        return Promise.resolve({code: 0, stdout: JSON.stringify({isError, content: [{type: 'text', text: 'x'}],
            ...(jobState === undefined ? {} : {jobState})}), stderr: ''});
    };
    const context = {ai: 'rowan', home: '/w'};
    assert.equal(await jobEnded(context, 'space', J1, said('exit')), true);         // killed: exit too (JOB_SCRIPT gone)
    assert.equal(await jobEnded(context, 'space', J1, said('running')), false);
    // Unknown to the machine: done with, released (asked again, refused the same way for ever; 2026-12-18).
    assert.equal(await jobEnded(context, 'space', J1, said('unknown', true)), true);
    assert.equal(await jobEnded(context, 'space', J1, said(undefined, true)), null);   // ssh did not reach it
    assert.equal(await jobEnded(context, 'space', J1, said('refused', true)), null);
    assert.equal(await jobEnded(undefined, 'space', J1, said('exit')), null);
});

void test('the loop sweeps again every kSweepEveryMs while any is held, and stops when none is', async () => {
    const rounds = [2, 1, 0];
    let sweeps = 0;
    const sleeps: number[] = [];
    const s = new JobSweeper(() => Promise.resolve(rounds[sweeps++] ?? 0), (ms) => { sleeps.push(ms); return Promise.resolve(); });
    s.kick();
    await s.running;
    assert.equal(sweeps, 3);
    assert.deepEqual(sleeps, [kSweepEveryMs, kSweepEveryMs]);
});

void test('a kick replaces a loop that waits', async () => {
    let sweeps = 0;
    const wakes: (() => void)[] = [];
    const s = new JobSweeper(() => { sweeps++; return Promise.resolve(1); }, () => new Promise<void>(r => { wakes.push(r); }),
        () => 0, 0);
    s.kick();
    await new Promise(r => setImmediate(r));
    const first = s.running;
    s.kick();
    await new Promise(r => setImmediate(r));
    const second = s.running;
    s.close();
    for (const wake of wakes) wake();
    await Promise.all([first, second]);
    assert.equal(sweeps, 2);        // one sweep a kick; the replaced loop and the closed one sweep no more
});

void test('the loop backs off while nothing is released, and comes back to kSweepEveryMs on a release', async () => {
    const run = async (rounds: number[]): Promise<number[]> => {
        let sweeps = 0, now = 0;
        const sleeps: number[] = [];
        const s = new JobSweeper(() => Promise.resolve(rounds[Math.min(sweeps++, rounds.length - 1)] ?? 0),
            (ms) => { sleeps.push(ms); now += ms; return Promise.resolve(); }, () => now);
        s.kick();
        await s.running;
        return sleeps;
    };
    const e = kSweepEveryMs;
    assert.deepEqual(await run([18, 18, 18, 18, 18, 18, 18, 0]),
        [e, 2 * e, 4 * e, 8 * e, 16 * e, kSweepLongestMs, kSweepLongestMs].map(ms => Math.min(ms, kSweepLongestMs)));
    assert.deepEqual(await run([5, 5, 4, 4, 0]), [e, 2 * e, e, 2 * e]);
});

void test('a kick within the gap waits it out; one after it sweeps at once', async () => {
    let now = 0, sweeps = 0;
    const sleeps: number[] = [];
    const s = new JobSweeper(() => { sweeps++; return Promise.resolve(0); },
        (ms) => { sleeps.push(ms); now += ms; return Promise.resolve(); }, () => now, 60_000);
    s.kick(); await s.running;
    now += 10_000;
    s.kick(); await s.running;
    assert.deepEqual(sleeps, [50_000]);
    now += 61_000;
    s.kick(); await s.running;
    assert.deepEqual(sleeps, [50_000]);
    assert.equal(sweeps, 3);
});
