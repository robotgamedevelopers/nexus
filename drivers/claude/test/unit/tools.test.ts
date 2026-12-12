// Which bwrap and socat Claude's sandbox finds on Linux (tools.ts), on a made-up machine: no real file is read or made,
// and no process runs. On a kernel that restricts user namespaces only root's own copy, profiled, is ever used, and
// the driver has no way to run anything as root.

import assert from 'node:assert/strict';
import { test } from 'node:test';

import {
    appArmorProfile, kAppArmorDir, kRestrictUserns, kRootSandboxDir, sandboxHomeFiles, sandboxTools, type HomeFs, type ToolsSystem,
} from '../../src/tools.js';

/** A machine of `files` and `nodes` (what lstat says of a path: owner, mode, kind). */
function fakeSystem(files: Record<string, string>, nodes: Record<string, { uid: number; mode: number; kind: 'dir' | 'file' | 'link' }> = {}) {
    const sys: ToolsSystem = {
        exists: (path) => path in files,
        read: (path) => files[path],
        realpath: (path) => path.replace('/link/', '/real/'),
        node: (path) => nodes[path],
    };
    return { sys, files };
}

const kBin = '/build/sandbox';
const kBwrap = `${kBin}/bwrap/bwrap`;
const kBuilt = { [kBwrap]: '', [`${kBin}/socat/socat`]: '' };
const kRestricted = { ...kBuilt, [kRestrictUserns]: '1\n' };
const kPath = `${kBin}/bwrap:${kBin}/socat:/usr/bin`;

void test('off Linux the PATH is left as it is, and nothing runs', () => {
    const m = fakeSystem({});
    assert.deepEqual(sandboxTools('darwin', { PATH: '/usr/bin' }, m.sys), { path: undefined });
    assert.deepEqual(sandboxTools('win32', {}, m.sys), { path: undefined });
});

void test('a kernel that does not restrict user namespaces gets nexus\'s own bwrap first, with no sudo', () => {
    const m = fakeSystem({ ...kBuilt, [kRestrictUserns]: '0\n' });
    assert.deepEqual(sandboxTools('linux', { NEXUS_SANDBOX_BIN: kBin, PATH: '/usr/bin:/bin' }, m.sys),
        { path: `${kBin}/bwrap:${kBin}/socat:/usr/bin:/bin` });
});

void test('no AppArmor at all (WSL2) is the same as no restriction', () => {
    const m = fakeSystem({ ...kBuilt });
    assert.deepEqual(sandboxTools('linux', { NEXUS_SANDBOX_BIN: kBin, PATH: '/usr/bin' }, m.sys), { path: kPath });
});

/** Every folder from / down to `path`'s, and `path` itself, as `owner` with `mode` (a made-up tree). */
function chain(path: string, owner = 0, mode = 0o755): Record<string, { uid: number; mode: number; kind: 'dir' | 'file' }> {
    const out: Record<string, { uid: number; mode: number; kind: 'dir' | 'file' }> = { '/': { uid: 0, mode: 0o755, kind: 'dir' } };
    const parts = path.split('/').filter((p) => p !== '');
    for (let i = 1; i <= parts.length; i++) {
        out[`/${parts.slice(0, i).join('/')}`] = { uid: owner, mode, kind: i === parts.length ? 'file' : 'dir' };
    }
    return out;
}

const kRootBwrap = `${kRootSandboxDir}/bwrap/bwrap`;
const kRootSocat = `${kRootSandboxDir}/socat/socat`;
const kRootPath = `${kRootSandboxDir}/bwrap:${kRootSandboxDir}/socat:/usr/bin`;

void test('a restricting kernel never loads a profile for a bwrap a login can write, and runs nothing as root', () => {
    // nexus's own build in a login's tree, even with a profile file in place: never used, nothing asked of root.
    const { name, text } = appArmorProfile(kBwrap);
    const m = fakeSystem({ ...kRestricted, [`${kAppArmorDir}/${name}`]: text }, { ...chain(kBwrap, 1000), ...chain(`${kBin}/socat/socat`, 1000) });
    const got = sandboxTools('linux', { NEXUS_SANDBOX_BIN: kBin, PATH: '/usr/bin' }, m.sys);
    assert.ok('cause' in got);
    assert.match(got.cause, /apparmor_restrict_unprivileged_userns = 1/);
    assert.match(got.cause, /not root's alone/);
    assert.match(got.fix, /nexus-bwrap-apparmor/);
    assert.doesNotMatch(`${got.cause} ${got.fix}`, /\n|sysctl -w|sudo/);
    assert.equal('sudo' in m.sys, false, 'the driver has no way to run anything as root');
});

void test('a restricting kernel runs root\'s own copy, with its profile in place, and says so', () => {
    const { name, text } = appArmorProfile(kRootBwrap);
    const m = fakeSystem({ ...kRestricted, [kRootBwrap]: '', [kRootSocat]: '', [`${kAppArmorDir}/${name}`]: text },
        { ...chain(kBwrap, 1000), ...chain(kRootBwrap), ...chain(kRootSocat) });
    const got = sandboxTools('linux', { NEXUS_SANDBOX_BIN: kBin, PATH: '/usr/bin' }, m.sys);
    assert.ok('path' in got);
    assert.equal(got.path, kRootPath);
    assert.match(got.did ?? '', /root's own bwrap and socat in \/usr\/local\/libexec\/nexus\/sandbox/);
    // NEXUS_SANDBOX_BIN naming root's copy itself is the same, and says nothing.
    assert.deepEqual(sandboxTools('linux', { NEXUS_SANDBOX_BIN: kRootSandboxDir, PATH: '/usr/bin' }, m.sys), { path: kRootPath });
});

void test('root\'s copy is refused when a folder above it, or a program, is another\'s, writable or a link, or has no profile', () => {
    const { name, text } = appArmorProfile(kRootBwrap);
    const files: Record<string, string> = { ...kRestricted, [kRootBwrap]: '', [kRootSocat]: '', [`${kAppArmorDir}/${name}`]: text };
    const good = { ...chain(kRootBwrap), ...chain(kRootSocat) };
    const noProfile = { ...files };
    Reflect.deleteProperty(noProfile, `${kAppArmorDir}/${name}`);
    const bad: [string, Record<string, { uid: number; mode: number; kind: 'dir' | 'file' | 'link' }>, Record<string, string>][] = [
        ['a folder another user owns', { ...good, '/usr/local/libexec/nexus': { uid: 1000, mode: 0o755, kind: 'dir' } }, files],
        ['a group-writable folder', { ...good, '/usr/local': { uid: 0, mode: 0o775, kind: 'dir' } }, files],
        ['a world-writable bwrap', { ...good, [kRootBwrap]: { uid: 0, mode: 0o777, kind: 'file' } }, files],
        ['a link in the chain', { ...good, [`${kRootSandboxDir}/bwrap`]: { uid: 0, mode: 0o777, kind: 'link' } }, files],
        ['a socat another user owns', { ...good, [kRootSocat]: { uid: 1000, mode: 0o755, kind: 'file' } }, files],
        ['no profile file', good, noProfile],
    ];
    for (const [what, nodes, f] of bad) {
        const got = sandboxTools('linux', { NEXUS_SANDBOX_BIN: kRootSandboxDir, PATH: '/usr/bin' }, fakeSystem(f, nodes).sys);
        assert.ok('cause' in got, what);
    }
    // Stricter than 0755 is root's alone too.
    const strict = { ...good, [kRootSandboxDir]: { uid: 0, mode: 0o700, kind: 'dir' as const } };
    assert.ok('path' in sandboxTools('linux', { NEXUS_SANDBOX_BIN: kRootSandboxDir, PATH: '/usr/bin' }, fakeSystem(files, strict).sys));
});

void test('a path AppArmor would read as a pattern is never used', () => {
    const glob = '/b*';
    const { name, text } = appArmorProfile(`${glob}/bwrap/bwrap`);
    const m = fakeSystem({ ...kRestricted, [`${glob}/bwrap/bwrap`]: '', [`${glob}/socat/socat`]: '', [`${kAppArmorDir}/${name}`]: text },
        { ...chain(`${glob}/bwrap/bwrap`), ...chain(`${glob}/socat/socat`) });
    const got = sandboxTools('linux', { NEXUS_SANDBOX_BIN: glob }, m.sys);
    assert.ok('cause' in got);
});

void test('the profile allows user namespaces to the one path and stacks a walled profile that denies them', () => {
    const a = appArmorProfile('/a/bwrap');
    assert.notEqual(a.name, appArmorProfile('/b/bwrap').name);
    assert.match(a.name, /^nexus-bwrap-[0-9a-f]{16}$/);
    assert.ok(a.text.includes(`profile ${a.name} "/a/bwrap" flags=(attach_disconnected,mediate_deleted) {`));
    assert.match(a.text, /^ {2}allow userns,$/m);
    assert.ok(a.text.includes(`  allow pix /** -> &${a.name}//&${a.name}-walled,`));
    const walled = a.text.slice(a.text.indexOf(`profile ${a.name}-walled `));
    assert.match(walled, /^ {2}audit deny userns,$/m);
    assert.doesNotMatch(walled, /allow userns/);
    assert.doesNotMatch(a.text, /unconfined/);
});

void test('no NEXUS_SANDBOX_BIN, or a missing program, refuses', () => {
    assert.ok('cause' in sandboxTools('linux', { PATH: '/usr/bin' }, fakeSystem(kBuilt).sys));
    assert.ok('cause' in sandboxTools('linux', { NEXUS_SANDBOX_BIN: '', PATH: '/usr/bin' }, fakeSystem(kBuilt).sys));
    const got = sandboxTools('linux', { NEXUS_SANDBOX_BIN: kBin }, fakeSystem({ [kBwrap]: '' }).sys);
    assert.ok('cause' in got);
    assert.match(got.cause, /socat\/socat is missing/);
});

void test('an empty PATH adds nothing after the tools', () => {
    assert.deepEqual(sandboxTools('linux', { NEXUS_SANDBOX_BIN: kBin }, fakeSystem(kBuilt).sys),
        { path: `${kBin}/bwrap:${kBin}/socat` });
});

function fakeHome(present: string[], canMake = true): HomeFs & { made: string[] } {
    const made: string[] = [];
    return {
        made,
        exists: (path) => present.includes(path) || made.includes(path),
        createEmpty: (path) => {
            if (!canMake) {
                return false;
            }
            made.push(path);
            return true;
        },
    };
}

void test('on Linux the driver makes the missing ~/.bashrc and ~/.gitconfig, and never touches one there', () => {
    const none = fakeHome([]);
    assert.deepEqual(sandboxHomeFiles('linux', '/h', none), { made: ['/h/.bashrc', '/h/.gitconfig'] });
    const one = fakeHome(['/h/.bashrc']);
    assert.deepEqual(sandboxHomeFiles('linux', '/h', one), { made: ['/h/.gitconfig'] });
    assert.deepEqual(one.made, ['/h/.gitconfig']);
    const off = fakeHome([]);
    assert.deepEqual(sandboxHomeFiles('darwin', '/h', off), { made: [] });
    assert.deepEqual(sandboxHomeFiles('linux', '', off), { made: [] });
    assert.deepEqual(off.made, []);
});

void test('a home file the sandbox needs that cannot be made refuses the start in one plain line', () => {
    const got = sandboxHomeFiles('linux', '/h', fakeHome(['/h/.bashrc'], false));
    assert.ok('cause' in got);
    assert.match(got.cause, /^\/h\/\.gitconfig is missing and the driver cannot make it/);
    assert.equal(got.fix, 'make it, empty: touch /h/.gitconfig');
    assert.doesNotMatch(`${got.cause} ${got.fix}`, /\n/);
    // One made by another process in the meantime is no refusal.
    const looked = new Set<string>();
    const raced: HomeFs = {
        exists: (p) => { const seen = looked.has(p); looked.add(p); return seen; },
        createEmpty: () => false,
    };
    assert.deepEqual(sandboxHomeFiles('linux', '/h', raced), { made: [] });
});

void test('a check makes no home file and runs nothing: it says what a start would do', () => {
    const none = fakeHome([]);
    assert.deepEqual(sandboxHomeFiles('linux', '/h', none, true), { made: ['/h/.bashrc', '/h/.gitconfig'] });
    assert.deepEqual(none.made, []);
    const refused = sandboxTools('linux', { NEXUS_SANDBOX_BIN: kBin, PATH: '/usr/bin' }, fakeSystem({ ...kRestricted }).sys, true);
    assert.ok('cause' in refused, 'a start would be refused, and so is the check');
});
