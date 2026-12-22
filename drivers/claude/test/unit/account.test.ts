// The account (src/account.ts): an account's directory and token file under a HOME made inside the test's working
// directory, each refusal with the file it names and the fix, the start refused before any harness (src/run.ts
// prepare), and Claude's environment: the account's login and no inherited one (src/env.ts).

import assert from 'node:assert/strict';
import { chmodSync, existsSync, fstatSync, mkdirSync, mkdtempSync, openSync, readFileSync, realpathSync, rmSync, statSync, symlinkSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { after, test } from 'node:test';

import {
    accountsDir, isAccount, kAccountsUnderHome, openConfigDir, readAccount, type Account, type AccountRefusal,
} from '../../src/account.js';
import { cacheEnv, claudeTmpOf, harnessEnv, isCredentialVariable, makeClaudeTmp, scrub, withoutCredentials } from '../../src/env.js';
import { kMeasuredClaude, type VersionRun } from '../../src/claude.js';
import { prepare as prepareStart, type Place } from '../../src/run.js';

/** A Claude that answers its version as the measured one: no process runs. */
const measured = (): VersionRun => ({ status: 0, out: `${kMeasuredClaude} (Claude Code)\n` });

/** The driver's start (run.ts prepare) with a --claude that answers as `measured` (one in `argv` wins). */
function prepare(...[argv, ...rest]: Parameters<typeof prepareStart>): ReturnType<typeof prepareStart> {
    const [isDir, find, openConfig, tools, place, version] = rest;
    return prepareStart(['--claude', '/opt/claude', ...argv], isDir, find, openConfig, tools, place ?? kNoFiles, version ?? measured);
}

/** A place with no files (a unit test's): every path resolves to itself, and is taken as a directory of the person's. */
const kNoFiles = { home: process.env['HOME'] ?? '', platform: process.platform, realpath: (p: string): string => p };

const home = mkdtempSync(join(process.cwd(), '.account-test-'));
after(() => { rmSync(home, { recursive: true, force: true }); });

function refusal(a: Account | AccountRefusal): AccountRefusal {
    assert.ok(!isAccount(a), 'an account where a refusal was expected');
    return a;
}

/** Makes the account `name`, with `token` in its token file at `mode` (no file if undefined). */
function makeAccount(name: string, token?: string, mode = 0o600): string {
    const dir = join(accountsDir(home), name);
    mkdirSync(dir, { recursive: true, mode: 0o700 });
    if (token !== undefined) {
        writeFileSync(join(dir, 'oauth-token'), token, { mode });
        chmodSync(join(dir, 'oauth-token'), mode);
    }
    return dir;
}

void test('a differently cased account cannot share a Claude token or state directory', () => {
    const dir = makeAccount('CaseExample', 'synthetic-token');
    const alias = join(accountsDir(home), 'caseexample');
    if (existsSync(alias)) {
        assert.match(refusal(readAccount(home, 'caseexample')).cause, /spelling/);
    } else {
        assert.match(refusal(readAccount(home, 'caseexample')).cause, /missing/);
    }
    const state = join(home, 'config', 'CaseExample');
    mkdirSync(state, { recursive: true, mode: 0o700 });
    const stateAlias = join(home, 'config', 'caseexample');
    if (existsSync(stateAlias)) {
        assert.match(openConfigDir({ dir, token: '', configDir: stateAlias }) ?? '', /spelling/);
    }
});

void test('an account is its directory under ~/.nexus/server/accounts and the one token in its file', () => {
    const dir = makeAccount('main', 'sk-ant-oat01-secret\n');
    assert.equal(dir, `${home}/.nexus/server/accounts/main`);
    const a = readAccount(home, 'main');
    assert.deepEqual(a, { name: 'main', dir, configDir: `${home}/.nexus/server/harness/claude/main`, token: 'sk-ant-oat01-secret' });
    makeAccount('crlf', '  tok-2\r\n\r\n');
    assert.deepEqual(readAccount(`${home}/`, 'crlf'), { name: 'crlf', dir: `${home}/.nexus/server/accounts/crlf`,
        configDir: `${home}/.nexus/server/harness/claude/crlf`, token: 'tok-2' });
});

void test('the logins are where the server looks for them: the one path of src/server/home.h', () => {
    // dist/test/unit -> the repository's root.
    const header = readFileSync(join(import.meta.dirname, '..', '..', '..', '..', '..', 'src', 'server', 'home.h'),
        'utf8');
    assert.ok(header.includes(`kAccountsUnderHome = "${kAccountsUnderHome}";`), 'home.h names another accounts path');
    assert.equal(accountsDir('/h/'), `/h/${kAccountsUnderHome}`);
});

void test('each missing or unsafe login is refused, naming the file and the fix, never the token', () => {
    const noHome = refusal(readAccount(undefined, 'main'));
    assert.match(noHome.cause, /HOME is not set/);
    assert.match(refusal(readAccount('', 'main')).cause, /HOME is not set/);

    for (const bad of ['', '.hidden', '../up', 'a/b', 'x'.repeat(65)]) {
        assert.match(refusal(readAccount(home, bad)).cause, /is not an account name/, bad);
    }

    const missing = refusal(readAccount(home, 'nobody'));
    const nobody = `${home}/.nexus/server/accounts/nobody`;
    assert.match(missing.cause, /has no directory/);
    assert.ok(missing.cause.includes(nobody));
    assert.ok(missing.fix.includes(`CLAUDE_CONFIG_DIR=${nobody} claude setup-token`));
    assert.ok(missing.fix.includes(`${nobody}/oauth-token with mode 0600`));

    const loggedOut = makeAccount('out');
    const out = refusal(readAccount(home, 'out'));
    assert.match(out.cause, /is not logged in/);
    assert.ok(out.cause.includes(`${loggedOut}/oauth-token is missing`));
    assert.ok(out.fix.includes(`CLAUDE_CONFIG_DIR=${loggedOut} claude setup-token`));

    makeAccount('open', 'sk-open-secret\n', 0o644);
    const open = refusal(readAccount(home, 'open'));
    assert.match(open.cause, /mode 0644, so others can read it/);
    assert.match(open.fix, /chmod 600/);
    makeAccount('group', 'sk-group-secret\n', 0o640);
    assert.match(refusal(readAccount(home, 'group')).cause, /mode 0640/);

    makeAccount('two', 'one\ntwo\n');
    assert.match(refusal(readAccount(home, 'two')).cause, /one token on one line/);
    makeAccount('empty', '\n');
    assert.match(refusal(readAccount(home, 'empty')).cause, /one token on one line/);

    const dirAccount = makeAccount('dir');
    mkdirSync(join(dirAccount, 'oauth-token'));
    assert.match(refusal(readAccount(home, 'dir')).cause, /not a regular file/);

    if (process.getuid?.() !== 0) {
        makeAccount('locked', 'sk-locked-secret\n', 0o000);
        assert.match(refusal(readAccount(home, 'locked')).cause, /cannot be read/);
    }

    // A token that is a link (to a file elsewhere, say another tool's login) is refused, whatever the target's mode.
    const elsewhere = join(home, 'elsewhere-token');
    writeFileSync(elsewhere, 'sk-elsewhere-secret\n', { mode: 0o600 });
    const linked = makeAccount('linked');
    symlinkSync(elsewhere, join(linked, 'oauth-token'));
    assert.match(refusal(readAccount(home, 'linked')).cause, /is a link/);

    // The account's directory must be the user's own, mode 0700, and not a link.
    const loose = makeAccount('loose', 'sk-loose-secret\n');
    chmodSync(loose, 0o755);
    const looseRefusal = refusal(readAccount(home, 'loose'));
    assert.match(looseRefusal.cause, /mode 0755/);
    assert.match(looseRefusal.fix, /chmod 700/);
    symlinkSync(makeAccount('real', 'sk-real-secret\n'), join(accountsDir(home), 'alias'));
    assert.match(refusal(readAccount(home, 'alias')).cause, /not a directory of this user's/);

    for (const name of ['nobody', 'out', 'open', 'group', 'two', 'empty', 'dir', 'locked', 'linked', 'loose', 'alias']) {
        const r = readAccount(home, name);
        assert.ok(!JSON.stringify(r).includes('secret'), name);
    }
});

void test('the start is refused with no-credential before any harness when the account has no login', () => {
    const findHere = (name: string): Account | AccountRefusal => readAccount(home, name);
    const r = prepare(['--account', 'nobody', '--cwd', '/w'], () => true, findHere);
    assert.ok('refusal' in r);
    assert.equal(r.refusal.length, 2);
    assert.equal(r.refusal[0]?.kind, 'hello');
    const e = r.refusal[1];
    assert.ok(e?.kind === 'error');
    assert.equal(e.code, 'no-credential');
    assert.ok(e.cause.includes(`${home}/.nexus/server/accounts/nobody`));
    assert.match(e.fix, /claude setup-token/);

    const noAccount = prepare(['--cwd', '/w'], () => true, findHere);
    assert.ok('refusal' in noAccount && noAccount.refusal[1]?.kind === 'error' && noAccount.refusal[1].code === 'other');

    makeAccount('ready', 'sk-ready-secret\n');
    const ok = prepare(['--account', 'ready', '--cwd', '/w'], () => true, findHere);
    assert.ok('account' in ok);
    assert.equal(ok.account.token, 'sk-ready-secret');
    assert.equal(ok.args.account, 'ready');
});

void test('both inherited context descriptors are bounded, decoded and closed', () => {
    const path = join(home, 'inherited-context');
    const find = (name: string) => ({ name, dir: '/h/a', configDir: '/h/c', token: 'test' });
    for (const flag of ['--startup-context-fd', '--primary-context-fd']) {
        for (const data of ['workspace instructions', ' ', 'x'.repeat(256 * 1024 + 1)]) {
            writeFileSync(path, data);
            const fd = openSync(path, 'r');
            const result = prepare(['--account', 'main', '--cwd', '/work', flag, String(fd)], () => true, find);
            assert.throws(() => fstatSync(fd), { code: 'EBADF' });
            if (data === 'workspace instructions') {
                assert.ok('args' in result);
                assert.equal(result.args.startupContext, data);
            } else {
                assert.ok('refusal' in result);
            }
        }
    }
});

void test('the start is refused before any account is read when the AI\'s sandbox cannot be set up', () => {
    let looked = false;
    const findAny = (name: string): Account | AccountRefusal => {
        looked = true;
        return { name, dir: '/h/a', configDir: '/h/c', token: 't' };
    };
    const setup = { cause: 'the sandbox\'s /b/bwrap/bwrap is missing', fix: 'build nexus-server again' };
    const r = prepare(['--account', 'ready', '--cwd', '/w'], () => true, findAny, () => undefined, setup);
    assert.ok('refusal' in r);
    assert.deepEqual(r.refusal.map((m) => m.kind), ['hello', 'error']);
    const e = r.refusal[1];
    assert.ok(e?.kind === 'error');
    assert.equal(e.cause, 'no sandbox for the AI: the sandbox\'s /b/bwrap/bwrap is missing');
    assert.equal(e.fix, 'build nexus-server again');
    assert.equal(looked, false, 'no account is read for a session that cannot start');
    // Without a refusal the same start goes on.
    assert.ok('account' in prepare(['--account', 'ready', '--cwd', '/w'], () => true, findAny, () => undefined, undefined));
});

void test('a limited AI starts only where the limit holds, else it is refused before any account is read', () => {
    let looked = false;
    const findAny = (name: string): Account | AccountRefusal => {
        looked = true;
        return { name, dir: '/h/a', configDir: '/h/c', token: 't' };
    };
    const linux = { home: '/h', platform: 'linux', realpath: (p: string): string => p.replace(/^\/link/, '/h') };
    const start = (cwd: string, place: Place = linux, more: string[] = []): ReturnType<typeof prepare> =>
        prepare(['--account', 'ready', '--cwd', cwd, '--limit', 'cwd', ...more], () => true, findAny, () => undefined,
            undefined, place);
    const refused = (r: ReturnType<typeof prepare>): string => {
        assert.ok('refusal' in r);
        const e = r.refusal[1];
        assert.ok(e?.kind === 'error' && e.code === 'other');
        assert.match(e.fix, /"limit"|"dir"|nexus-server/);
        return e.cause;
    };
    assert.match(refused(start('/h')), /is the home directory/);
    assert.match(refused(start('/link')), /^this AI's directory \/link is not its own real path \(it is \/h: a link stands in its path\): the wall grants a directory only as itself/,
        'a link is refused, whatever it names (HOME here)');
    assert.match(refused(start('/')), /root of the file system/);
    assert.match(refused(start('/h/.nexus/server')), /inside ~\/.nexus/);
    assert.match(refused(start('/h/.ssh')), /inside ~\/.ssh/);
    assert.match(refused(start('/h/.nexus')), /holds ~\/.nexus/);
    assert.match(refused(start('/h/w', { ...linux, platform: 'win32' })), /cannot limit it on win32/);
    assert.match(refused(start('/h/w', { ...linux, home: '' })), /HOME is not set/);
    assert.equal(looked, false, 'no account is read for a limited session that cannot start');
    // Its own directory, anywhere else: under HOME, or beside it.
    assert.ok('account' in start('/h/w'));
    assert.ok('account' in start('/srv/proj'));
    assert.ok('account' in start('/h/w', { ...linux, platform: 'darwin' }));
    assert.ok('account' in start('/h/w', linux, ['--claude', '/bin/claude']), 'the person\'s own Claude keeps the limit');
    // Unlimited, the same places start as before.
    assert.ok('account' in prepare(['--account', 'ready', '--cwd', '/h'], () => true, findAny, () => undefined, undefined, linux));
    // The directory must be its own real path: one a link names elsewhere is refused, never resolved and granted, and
    // it is resolved once.
    let calls = 0;
    const moving = { ...linux, realpath: (p: string): string => {
        if (p !== '/link/w') {
            return p;
        }
        calls += 1;
        return calls === 1 ? '/srv/w' : '/h';
    } };
    assert.match(refused(start('/link/w', moving)), /not its own real path \(it is \/srv\/w: a link stands in its path\)/);
    assert.equal(calls, 1);
    assert.match(refused(start('/gone', { ...linux, realpath: () => { throw new Error('ENOENT'); } })), /does not resolve/);
    // Not limited, it is inside the wall all the same (every AI but the admin): the same refusal. The admin, with no
    // wall, works in the directory as given.
    const plain = prepare(['--account', 'ready', '--cwd', '/link/w'], () => true, findAny, () => undefined, undefined, linux);
    assert.match(refused(plain), /^this AI's directory \/link\/w is not its own real path \(it is \/h\/w/);
    const admin = prepare(['--account', 'ready', '--cwd', '/link/w', '--no-sandbox'], () => true, findAny, () => undefined, undefined, linux);
    assert.ok('args' in admin && admin.args.cwd === '/link/w', 'the admin: the directory as given');
    const own = prepare(['--account', 'ready', '--cwd', '/srv/w'], () => true, findAny, () => undefined, undefined, linux);
    assert.ok('args' in own && own.args.cwd === '/srv/w', 'unlimited, in a directory that is itself: as given');
    // On macOS the system's own links at the root and the case of a name are the same directory: started, in its real path.
    const mac = { home: '/Users/h', platform: 'darwin', realpath: (p: string): string => p.replace(/^\/tmp/, '/private/tmp').replace('/users/', '/Users/') };
    const aliased = start('/tmp/w', mac);
    assert.ok('args' in aliased && aliased.args.cwd === '/private/tmp/w', JSON.stringify(aliased));
    const cased = start('/users/x/w', mac);
    assert.ok('args' in cased && cased.args.cwd === '/Users/x/w', JSON.stringify(cased));
    assert.match(refused(start('/tmp/w', { ...mac, platform: 'linux' })), /not its own real path/, 'elsewhere /tmp is no alias');
    // What stands at the name, where the place says: a link, something that is no directory, another user's.
    const stands = (at: { dir: boolean; link: boolean; uid: number } | undefined, real = '/srv/w') => start('/srv/w', { ...linux,
        realpath: (p: string) => (p === '/srv/w' ? real : p), uid: 501,
        lstat: () => (at === undefined ? undefined : { isDirectory: () => at.dir, isSymbolicLink: () => at.link, uid: at.uid }) });
    assert.ok('account' in stands({ dir: true, link: false, uid: 501 }));
    assert.match(refused(stands({ dir: false, link: true, uid: 501 }, '/person/files')),
        /^this AI's directory \/srv\/w is a symbolic link \(to \/person\/files\): the wall grants a directory only as itself, owned by the person nexus runs as, and never what a link names$/);
    assert.match(refused(stands({ dir: false, link: false, uid: 501 })), /^this AI's directory \/srv\/w is not a directory: /);
    assert.match(refused(stands({ dir: true, link: false, uid: 0 })), /^this AI's directory \/srv\/w belongs to another user \(uid 0\), not the person nexus runs as: /);
    // Its temporary directory (TMPDIR), where the place names one: the server's own for it, itself, or no start.
    const withTmp = (tmp: string, realTmp = tmp) => start('/srv/w', { ...linux, tmp, realpath: (p: string) => (p === tmp ? realTmp : p) });
    assert.ok('account' in withTmp('/t/nexus-ai-w-1'));
    assert.match(refused(withTmp('')), /^this AI was given no temporary directory of its own \(TMPDIR\), and it is not left to the login's$/);
    assert.match(refused(withTmp('/t/nexus-ai-w-1', '/person/files')),
        /^this AI's temporary directory \/t\/nexus-ai-w-1 is not its own real path \(it is \/person\/files: a link stands in its path\): the wall grants/);
    const adminTmp = prepare(['--account', 'ready', '--cwd', '/srv/w', '--no-sandbox'], () => true, findAny, () => undefined, undefined, { ...linux, tmp: '' });
    assert.ok('args' in adminTmp, 'the admin has no wall: nothing is asked of its temporary directory');
});

void test('Claude gets the account\'s directory, none it inherited, and its token in no environment', () => {
    const { env } = scrub({
        CLAUDE_CONFIG_DIR: '/Users/me/.claude', CLAUDE_CODE_OAUTH_TOKEN: 'inherited', ANTHROPIC_API_KEY: 'k',
        PATH: '/bin', HOME: '/h',
    });
    const account: Account = { name: 'main', dir: '/h/.nexus/server/accounts/main',
        configDir: '/h/.nexus/server/harness/claude/main', token: 'own' };
    const harness = harnessEnv(env, account);
    assert.deepEqual(harness, { PATH: '/bin', HOME: '/h', CLAUDE_CONFIG_DIR: '/h/.nexus/server/harness/claude/main' });
    assert.ok(!Object.values(harness).includes('own'), 'the token is in Claude\'s environment');
});

// nexus-server's environment reaches every driver. A walled AI's commands get none of the credentials in it: what it
// needs reaches it through the server's tools.
void test('a walled AI\'s commands get no credential from the server\'s environment, and keep the rest', () => {
    for (const name of ['GH_TOKEN', 'GITHUB_TOKEN', 'HCLOUD_TOKEN', 'AWS_SECRET_ACCESS_KEY', 'AWS_PROFILE', 'OPENAI_API_KEY',
        'NPM_TOKEN', 'DB_PASSWORD', 'SIGNING_PASSPHRASE', 'GOOGLE_APPLICATION_CREDENTIALS', 'SSH_AUTH_SOCK', 'SSH_AGENT_PID',
        'my_secret', 'DEPLOY_PRIVATE_KEY', 'NOVA_SECRETS_STORE']) {
        assert.ok(isCredentialVariable(name), name);
    }
    const kept = withoutCredentials({ PATH: '/usr/bin', HOME: '/h', LANG: 'C', TMPDIR: '/t', GOPATH: '/g', GIT_CONFIG_COUNT: '1',
        GIT_CONFIG_KEY_0: 'core.fsmonitor', GIT_CONFIG_VALUE_0: 'false', NEXUS_BUS_AI: 'a', GH_TOKEN: 'x', HCLOUD_TOKEN: 'y' });
    assert.deepEqual(kept.removed, ['GH_TOKEN', 'HCLOUD_TOKEN']);
    assert.deepEqual(Object.keys(kept.env).sort(), ['GIT_CONFIG_COUNT', 'GIT_CONFIG_KEY_0', 'GIT_CONFIG_VALUE_0', 'GOPATH', 'HOME',
        'LANG', 'NEXUS_BUS_AI', 'PATH', 'TMPDIR']);
});

void test('a walled AI\'s temporary files and caches are in its own temporary directory, the ones it set kept', () => {
    const out = cacheEnv({ PATH: '/usr/bin', XDG_CACHE_HOME: '/home/person/.cache', GOCACHE: '/w/go' }, '/t/ai');
    assert.deepEqual(out, {
        PATH: '/usr/bin', TMPDIR: '/t/ai', CLAUDE_CODE_TMPDIR: claudeTmpOf('/t/ai'), TMPPREFIX: '/t/ai/zsh',
        PYTHONPYCACHEPREFIX: '/t/ai/pycache', XDG_CACHE_HOME: '/t/ai/cache', GOCACHE: '/w/go', npm_config_cache: '/t/ai/npm',
    });
    assert.equal(cacheEnv({}, '/t/ai')['GOCACHE'], '/t/ai/go-build');
    // Claude's own directory is named by the temporary directory the driver was given, not the one it makes in it.
    assert.equal(cacheEnv({ TMPDIR: '/t/server-ai' }, '/t/server-ai/nexus-ai-x')['CLAUDE_CODE_TMPDIR'], claudeTmpOf('/t/server-ai'));
});

void test('Claude\'s temporary directory is short, by the real /tmp, and one per AI', () => {
    // The server's per-AI directory on macOS: Claude's per-login directory under it would be far past 44 bytes.
    const tmp = '/var/folders/1j/34tdcgdn6474rw4l1964vdlr0000gn/T/nexus-ai-a-project-with-a-long-name-0123abcd';
    const dir = claudeTmpOf(tmp, '/private/tmp');
    assert.match(dir, /^\/private\/tmp\/nx-[0-9a-f]{8}$/);
    // Claude takes it only when <dir>/claude-<uid> fits its 44 bytes, for any uid up to 10 digits.
    assert.ok(Buffer.byteLength(`${dir}/claude-4294967295`) <= 44, dir);
    assert.equal(claudeTmpOf(tmp, '/private/tmp'), dir);
    assert.equal(claudeTmpOf(`${tmp}/`, '/private/tmp'), dir);
    assert.notEqual(claudeTmpOf(`${tmp}x`, '/private/tmp'), dir);
    // By default under /tmp's real path, never through the link the wall does not read.
    assert.ok(claudeTmpOf(tmp).startsWith(`${realpathSync('/tmp')}/nx-`));
    // Made private to the login; a folder others could write or a link is refused.
    const made = join(home, 'claude-tmp');
    makeClaudeTmp(made);
    assert.equal(statSync(made).mode & 0o777, 0o700);
    const open = join(home, 'claude-tmp-open');
    mkdirSync(open, { mode: 0o755 });
    chmodSync(open, 0o755);
    assert.throws(() => { makeClaudeTmp(open); }, /not a private directory/);
    const link = join(home, 'claude-tmp-link');
    symlinkSync(made, link);
    assert.throws(() => { makeClaudeTmp(link); }, /not a private directory/);
});
