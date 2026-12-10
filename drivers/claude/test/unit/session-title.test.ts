// Claude Code's own name for the session (src/session-title.ts; docs/driver-protocol.md `name`; models/HarnessName.tla):
// read from the session's transcript, whose title lines are Claude Code's own (ai-title, custom-title; Claude Code
// 2.1.336's transcripts on this fleet). Files are bytes in memory: no process, clock or network.

import assert from 'node:assert/strict';
import { test } from 'node:test';

import { Driver } from '../../src/driver.js';
import type { DriverMessage } from '../../src/protocol.js';
import { SessionTitle, projectFolder, type TitleFiles } from '../../src/session-title.js';
import { result } from '../fake-harness.js';
import { line, settle, TestHost } from './host.js';

const S = 'session-1';
const kProjects = '/config/projects';
const kCwd = '/work';

class Files implements TitleFiles {
    readonly bytes = new Map<string, Buffer>();
    reads = 0;
    read(path: string, from: number, max: number): Uint8Array | undefined {
        const f = this.bytes.get(path);
        if (f === undefined) return undefined;
        this.reads++;
        return f.subarray(Math.min(from, f.length), Math.min(from + max, f.length));
    }
    list(dir: string): string[] {
        return [...new Set([...this.bytes.keys()].filter((p) => p.startsWith(`${dir}/`))
            .map((p) => p.slice(dir.length + 1).split('/')[0] ?? ''))];
    }
    add(path: string, text: string): void {
        this.bytes.set(path, Buffer.concat([this.bytes.get(path) ?? Buffer.alloc(0), Buffer.from(text)]));
    }
}

const path = (session: string, folder = projectFolder(kCwd)): string => `${kProjects}/${folder}/${session}.jsonl`;
const ai = (name: string): string => JSON.stringify({ type: 'ai-title', aiTitle: name, sessionId: S }) + '\n';
const custom = (name: string): string => JSON.stringify({ type: 'custom-title', customTitle: name, sessionId: S }) + '\n';
const user = '{"type":"user","message":{"role":"user","content":"hello"}}\n';

void test('session title: Claude\'s own title, then a /rename, which wins over a later title of Claude\'s', () => {
    const files = new Files();
    const t = new SessionTitle(files, kProjects, kCwd);
    t.learn(S);
    assert.equal(t.check(), undefined, 'no file yet: nothing');
    files.add(path(S), user + ai('Pong reply request'));
    assert.equal(t.check(), 'Pong reply request');
    assert.equal(t.check(), undefined, 'unchanged: said once');
    files.add(path(S), custom('the release') + user + ai('Something else'));
    assert.equal(t.check(), 'the release');
    files.add(path(S), ai('Pong reply request') + custom('the release'));    // a resume writes both again
    assert.equal(t.check(), undefined);
});

void test('session title: a line Claude is still writing is read once it is whole, across small pieces', () => {
    const files = new Files();
    const t = new SessionTitle(files, kProjects, kCwd, 5);
    t.learn(S);
    const whole = ai('café — named');
    const cut = Buffer.from(whole).length - 7;
    files.bytes.set(path(S), Buffer.concat([Buffer.from(user), Buffer.from(whole).subarray(0, cut)]));
    assert.equal(t.check(), undefined);
    assert.equal(t.state().off, Buffer.from(user).length, 'its place is the end of the last whole line');
    files.bytes.set(path(S), Buffer.concat([files.bytes.get(path(S)) ?? Buffer.alloc(0), Buffer.from(whole).subarray(cut)]));
    assert.equal(t.check(), 'café — named');
});

void test('session title: a new session is read from its start, its own name only', () => {
    const files = new Files();
    const t = new SessionTitle(files, kProjects, kCwd);
    t.learn(S);
    files.add(path(S), custom('old work') + user + user);
    assert.equal(t.check(), 'old work');
    t.learn('session-2');
    files.add(path('session-2'), ai('new work'));
    assert.equal(t.check(), 'new work');
    assert.deepEqual(t.state(), { session: 'session-2', off: Buffer.from(ai('new work')).length, custom: '', ai: 'new work', said: 'new work' });
});

void test('session title: a file in a folder Claude shortened is found by its name; nothing of other lines is taken', () => {
    const files = new Files();
    const t = new SessionTitle(files, kProjects, kCwd);
    t.learn(S);
    files.add(path(S, 'Users-someone-a-very-long-path-1a2b3c'), user
        + '{"type":"assistant","message":{"content":[{"type":"text","text":"my-title\\""}]}}\n'
        + '{"type":"ai-title","aiTitle":"   "}\n' + '{"type":"ai-title","aiTitle":7}\n' + 'not json -title"\n' + ai('  found  '));
    assert.equal(t.check(), 'found');
});

void test('session title: no session, no name; only what was added is read again', () => {
    const files = new Files();
    const t = new SessionTitle(files, kProjects, kCwd);
    assert.equal(t.check(), undefined);
    t.learn(S);
    files.add(path(S), ai('x') + user.repeat(100));
    assert.equal(t.check(), 'x');
    const before = t.state().off;
    assert.equal(before, Buffer.from(ai('x') + user.repeat(100)).length);
    assert.equal(t.check(), undefined);
    assert.equal(t.state().off, before);
});

/** The name lines, in order, and the turns' ends among them. */
function names(out: DriverMessage[]): string[] {
    return out.flatMap((m) => m.kind === 'name' ? [`name ${m.text}`] : m.kind === 'done' ? [`done ${String(m.turn)}`]
        : m.kind === 'session' ? ['session'] : []);
}

void test('driver: Claude\'s name for the session follows its session line and each turn\'s done', async () => {
    const files = new Files();
    files.add(path(S), custom('kept from before'));
    const host = new TestHost();
    host.title = new SessionTitle(files, kProjects, kCwd);
    const driver = new Driver(host, { account: 'main', cwd: kCwd, settingSources: [] });
    driver.start();
    await settle();
    assert.deepEqual(names(host.take()), ['session', 'name kept from before']);
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'Name yourself.' }));
    await settle();
    files.add(path(S), user + custom('renamed'));
    host.harness.emit(result(S));
    await settle();
    assert.deepEqual(names(host.take()), ['done 1', 'name renamed']);
    driver.feed(line({ kind: 'send', turn: 2, prompt: 'Again.' }));
    await settle();
    host.harness.emit(result(S));
    await settle();
    assert.deepEqual(names(host.take()), ['done 2'], 'unchanged: not said again');
});
