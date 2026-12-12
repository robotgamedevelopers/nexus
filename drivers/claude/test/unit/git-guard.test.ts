// Where the git guard's git comes from (src/wall.ts pinnedGit, kGitPlaces) and the environment that puts the guard
// first (guardedGitEnv), over a fake file system: no process, no time. The guard itself, with real git and the
// submodule canary, is the functional test (test/functional/git-guard.test.ts).

import assert from 'node:assert/strict';
import { test } from 'node:test';

import { canonicalPath, gitGuardPath, guardedGitEnv, kGitGuardDir, kGitPlaces, pinnedGit } from '../../src/wall.js';

const same = (p: string): string => p;

void test('the pinned git is the first fixed place that holds one, never PATH and never the macOS trampoline', () => {
    const linux = new Set(['/usr/local/bin/git', '/bin/git']);
    assert.equal(pinnedGit('linux', (p) => linux.has(p), same), '/bin/git');
    assert.equal(pinnedGit('linux', () => false, same), undefined);
    assert.equal(pinnedGit('win32', () => true, same), undefined);
    for (const places of Object.values(kGitPlaces)) {
        for (const p of places) assert.ok(p.startsWith('/') || p.startsWith('<xcode-select>/'), p);
    }
    assert.ok(!(kGitPlaces['darwin'] ?? []).includes('/usr/bin/git'), 'macOS never pins /usr/bin/git, the xcrun trampoline');
    // Homebrew's first; with none, the selected developer directory's, by the link xcode-select keeps.
    const mac = new Set(['/opt/homebrew/bin/git', '/Library/Developer/CommandLineTools/usr/bin/git']);
    assert.equal(pinnedGit('darwin', (p) => mac.has(p), same), '/opt/homebrew/bin/git');
    const xcode = (p: string): string => (p === '/var/db/xcode_select_link' ? '/Applications/Xcode-beta.app/Contents/Developer' : p);
    assert.equal(pinnedGit('darwin', (p) => p === '/Applications/Xcode-beta.app/Contents/Developer/usr/bin/git', xcode),
        '/Applications/Xcode-beta.app/Contents/Developer/usr/bin/git');
    // A place that resolves to the trampoline, or to the guard itself, is passed over.
    const toTrampoline = (p: string): string => (p === '/usr/local/bin/git' ? '/usr/bin/git' : p);
    assert.equal(pinnedGit('darwin', (p) => p === '/usr/local/bin/git' || mac.has(p), toTrampoline), '/opt/homebrew/bin/git');
    assert.equal(pinnedGit('darwin', (p) => p === '/usr/local/bin/git', toTrampoline), undefined);
    const toGuard = (p: string): string => (p === '/usr/bin/git' ? `${kGitGuardDir}/git` : p);
    assert.equal(pinnedGit('linux', (p) => p === '/usr/bin/git' || p === '/bin/git', toGuard), '/bin/git');
});

void test('the guard goes first on PATH, with the pinned git named for it and nothing else changed', () => {
    const env = { PATH: '/a:/b', GIT_CONFIG_COUNT: '1', NEXUS_REAL_GIT: '/somewhere/else/git' };
    const sys = `${kGitGuardDir}:/usr/bin:/bin`;
    assert.deepEqual(guardedGitEnv(env, '/usr/bin/git', '/g'),
        { PATH: `${kGitGuardDir}:/a:/b`, GIT_CONFIG_COUNT: '1', NEXUS_REAL_GIT: '/usr/bin/git', NEXUS_GIT_PATH: '/g' });
    // None pinned: none named, whatever the environment said, so the guard refuses rather than run another.
    assert.deepEqual(guardedGitEnv(env, undefined), { PATH: `${kGitGuardDir}:/a:/b`, GIT_CONFIG_COUNT: '1', NEXUS_GIT_PATH: sys });
    assert.deepEqual(guardedGitEnv({ PATH: '/a' }, 'git'), { PATH: `${kGitGuardDir}:/a`, NEXUS_GIT_PATH: sys });
    assert.equal(guardedGitEnv({}, '/bin/git')['PATH'], `${kGitGuardDir}:/usr/bin:/bin`);
    assert.ok(kGitGuardDir.endsWith('/bin/git-guard'));
});

void test('git\'s PATH keeps no folder inside one the AI writes: no empty or relative entry, denied or not', () => {
    // A fake volume: /tmp is /private/tmp; /Work/AI is how the AI's folder is spelled, /work/ai its real name (a
    // case-insensitive volume); /home/p/Cafe\u0301 is decomposed, its real name composed. Nothing below these exists.
    const exists = new Map([['/tmp', '/private/tmp'], ['/private/tmp', '/private/tmp'], ['/work/ai', '/work/ai'],
        ['/Work/AI', '/work/ai'], ['/home/p', '/home/p'], ['/home/p/.nexus', '/home/p/.nexus'], ['/usr/bin', '/usr/bin'],
        ['/opt/homebrew/bin', '/opt/homebrew/bin'], ['/home/p/Caf\u00e9', '/home/p/Caf\u00e9'],
        ['/home/p/Cafe\u0301', '/home/p/Caf\u00e9'], ['/', '/']]);
    const real = (p: string): string => {
        const r = exists.get(p);
        if (r === undefined) throw new Error(`ENOENT ${p}`);
        return r;
    };
    const driverBin = '/home/p/.nexus/server/current/drivers/claude/bin';
    const path = ['/usr/bin', '', '.', 'bin', '/work/ai/bin', '/Work/AI/.venv/bin', '/tmp/new/bin',
        '/home/p/Cafe\u0301/bin', '/opt/homebrew/bin', '/usr/bin', driverBin].join(':');
    // The AI writes its folder (named by its other spelling), the temporary folder and a folder in HOME with a
    // composed name; ~/.nexus, where the driver's programs are, is not among them.
    const got = gitGuardPath(path, ['/Work/AI', '/private/tmp', '/home/p/Caf\u00e9'], real);
    // Under the AI's folder by any spelling, a folder in the temporary one that does not exist yet (its deepest folder
    // that does is resolved), and a decomposed spelling of a writable folder: all left out.
    assert.equal(got, [kGitGuardDir, '/usr/bin', '/opt/homebrew/bin', driverBin].join(':'));
    assert.equal(gitGuardPath('', [], real), kGitGuardDir);
    assert.equal(gitGuardPath('/work/ai', ['/work/ai'], real), kGitGuardDir, 'a writable folder itself never stays');
});

void test('canonicalPath resolves the deepest folder that exists and keeps the rest', () => {
    const real = (p: string): string => {
        if (p === '/tmp') return '/private/tmp';
        if (p === '/') return '/';
        throw new Error('ENOENT');
    };
    assert.equal(canonicalPath('/tmp/a/b/', real), '/private/tmp/a/b');
    assert.equal(canonicalPath('/x/y', real), '/x/y');
    assert.equal(canonicalPath('/x/Cafe\u0301', real), '/x/Caf\u00e9');
});
