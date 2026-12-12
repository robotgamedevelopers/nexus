// Where the git guard's git comes from (src/wall.ts pinnedGit, kGitPlaces) and the environment that puts the guard
// first (guardedGitEnv), over a fake file system: no process, no time. The guard itself, with real git and the
// submodule canary, is the functional test (test/functional/git-guard.test.ts).

import assert from 'node:assert/strict';
import { test } from 'node:test';

import { gitGuardPath, guardedGitEnv, kGitGuardDir, kGitPlaces, pinnedGit } from '../../src/wall.js';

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

void test('git\'s PATH keeps only folders the AI cannot write or swap: no empty or relative entry, nothing it reaches', () => {
    const real = (p: string): string => p.replace(/^\/tmp(\/|$)/, '/private/tmp$1');
    const driverBin = '/home/p/.nexus/server/current/drivers/claude/bin';
    const path = ['/usr/bin', '', '.', 'bin', '/work/ai/bin', '/tmp/x/bin', '/home/p/.local/bin', '/home/p/proj/bin',
        '/opt/homebrew/bin', '/usr/bin', '/private/tmp/y', '/work/ai/.venv/bin', driverBin, '/home/p/.nexus/mem/bin'].join(':');
    // The AI writes its directory, the temporary ones, HOME (not limited) and its memory folder in ~/.nexus. The wall
    // denies its PATH folders under HOME, a virtualenv's bin and the whole of ~/.nexus.
    const got = gitGuardPath(path, ['/work/ai', '/private/tmp', '/home/p', '/home/p/.nexus/mem'],
        ['/home/p/.local/bin', '/work/ai/.venv/bin', '/home/p/.nexus'], real);
    // ~/.local/bin and .venv/bin are denied but their parents are not: renaming the parent swaps them, so they go.
    // The driver's folder stays: ~/.nexus, HOME's child, is denied whole and cannot be renamed. The memory folder in it
    // is written, so a folder in that goes.
    assert.equal(got, [kGitGuardDir, '/usr/bin', '/opt/homebrew/bin', driverBin].join(':'));
    assert.equal(gitGuardPath('', [], [], real), kGitGuardDir);
    assert.equal(gitGuardPath('/w', ['/w'], ['/w'], real), kGitGuardDir, 'a writable folder itself never stays');
});
