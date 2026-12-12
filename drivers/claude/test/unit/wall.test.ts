// The token wall's pieces (src/wall.ts), and the account's Claude state kept apart from its login (src/account.ts
// openConfigDir): what the sandbox, the deny rules and the hook are built from, and what the hook refuses, over a fake
// file system. No process, no socket, no time; files only inside the test's working directory. The wall end to end,
// against the real Claude, is the functional test (test/functional/wall.test.ts).

import assert from 'node:assert/strict';
import { claudeTmpOf, withoutCredentials } from '../../src/env.js';
import { existsSync, linkSync, lstatSync, mkdirSync, mkdtempSync, readdirSync, readFileSync, realpathSync, rmSync, symlinkSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { dirname, join } from 'node:path';
import { after, test } from 'node:test';

import {
    configDirOf, isAccount, kClaudeStateFiles, kMaxStateFileBytes, openConfigDir, readAccount,
} from '../../src/account.js';
import {
    bothForms, configFiles, folded, hardenedGitEnv, kClaudeSandboxProtects, kGitHardening, kCredentialNames, kCredentialStores, kGitNameRules, kLimitedReadsUnderHome, kLoginVariables, kNoSettingsHooks, kSystemReads, hasWildcard, limitedRefusal, limitOf, nexusOutsideState, novaReserveDir, kNovaReserveDir, processWallDirs, programsOf, projectStateOf, realOf, toolRefusal, wallDenyRules, wallHooks, wallOf, wallOptions, wallSandbox, wayOut, widenToWall,
    type Wall, type WallFs,
} from '../../src/wall.js';
import { kSocketRoot } from '../../src/git-grant.js';
import { LeakScan } from '../leak-scan.js';

const scratch = mkdtempSync(join(process.cwd(), '.wall-unit-'));
after(() => { rmSync(scratch, { recursive: true, force: true }); });

// macOS's /var is /private/var: the fake resolves /var/home the same way.
const realpath = (p: string): string => p.replace(/^\/var\//, '/private/var/');

void test('the wall names the accounts\' directory and the config files in both spellings', () => {
    assert.deepEqual(bothForms('/h/x/', realpath), ['/h/x']);
    assert.deepEqual(bothForms('/var/h', realpath), ['/var/h', '/private/var/h']);
    assert.deepEqual(bothForms('/gone', () => { throw new Error('ENOENT'); }), ['/gone']);
    const wall = wallOf('/var/home', '/w', '/var/home/.nexus/server/harness/claude/main', realpath, [], {}, () => true);
    for (const name of ['accounts', 'vault', 'vault-jobs', 'tool-grants']) {
        assert.ok(wall.secrets.includes('/var/home/.nexus/server/' + name));
        assert.ok(wall.secrets.includes('/private/var/home/.nexus/server/' + name));
    }
    // Lockdown step 1: the person's credential stores, for every AI but the admin (which has no wall at all).
    for (const store of kCredentialStores) {
        assert.ok(wall.secrets.includes('/var/home/' + store), store);
    }
    const named = wallOf('/h', '/w', '/h/.nexus/server/harness/claude/main', (p) => p, [],
        { NOVA_SECRETS_STORE: '/srv/secrets/', NOVA_SECRETS_KEY: 'relative', NOVA_SECRETS_PINS: '/' }, () => true);
    assert.ok(named.secrets.includes('/srv/secrets'));
    const none = wallOf('/h', '/w', '/h/.nexus/server/harness/claude/main', (p) => p, [], {}, (p) => p.endsWith('/.config/gh'));
    assert.ok(none.secrets.includes('/h/.config/gh') && !none.secrets.includes('/h/.netrc'));
    assert.ok(!named.secrets.includes('relative') && !named.secrets.includes('/'));
    assert.ok(wallDenyRules(named).some((r) => r.includes('/h/.config/gh')));
    for (const f of configFiles('/w', '/var/home/.nexus/server/harness/claude/main', '/var/home')) {
        assert.ok(wall.config.includes(f), f);
    }
    assert.ok(wall.config.includes('/private/var/home/.nexus/server/harness/claude/main/settings.json'));
    assert.ok(wall.config.includes('/w/.claude/settings.local.json'));
    assert.ok(wall.config.includes('/w/.mcp.json'));
    // Claude's state is never inside the logins' directory, so that the directory can be walled whole.
    assert.ok(!configDirOf('/h', 'main').startsWith('/h/.nexus/server/accounts'));
});

const wall: Wall = {
    secrets: ['/h/.nexus/server/accounts'],
    config: configFiles('/w', '/h/.nexus/server/harness/claude/main', '/h'),
};

void test('the sandbox is on with no way out, the directory unreadable and unwritable, the login variables unset', () => {
    const s = wallSandbox(wall, ['/h', '/w'], 4321);
    assert.deepEqual(s.network, { httpProxyPort: 4321, socksProxyPort: 4321 });
    assert.equal(s.enabled, true);
    assert.equal(s.failIfUnavailable, true);
    assert.equal(s.allowUnsandboxedCommands, false);
    assert.equal(s.autoAllowBashIfSandboxed, true);
    assert.deepEqual(s.filesystem.denyRead, ['/h/.nexus/server/accounts']);
    // The startup files Claude's sandbox protects itself stay out of its denyWrite (kClaudeSandboxProtects).
    assert.ok(wall.config.includes('/h/.bashrc') && !s.filesystem.denyWrite.includes('/h/.bashrc'));
    assert.deepEqual(s.filesystem.denyWrite, ['/h/.nexus/server/accounts',
        ...wall.config.filter((p) => !kClaudeSandboxProtects.has(p.slice(p.lastIndexOf('/') + 1)))]);
    assert.deepEqual(s.filesystem.allowWrite, ['/h', '/w']);
    assert.deepEqual(s.credentials.files, [{ path: '/h/.nexus/server/accounts', mode: 'deny' }]);
    const denied: string[] = s.credentials.envVars.map((v) => v.name);
    for (const name of ['CLAUDE_CODE_OAUTH_TOKEN', 'CLAUDE_CODE_OAUTH_TOKEN_FILE_DESCRIPTOR', 'ANTHROPIC_API_KEY']) {
        assert.ok(denied.includes(name), name);
    }
    assert.deepEqual(denied, [...kLoginVariables]);
    assert.deepEqual(s.credentials.envVars.map((v) => v.mode as string), kLoginVariables.map(() => 'deny'));
});

void test('the deny rules keep the file tools out of the directory and off the config files', () => {
    const rules = wallDenyRules(wall);
    for (const r of ['Read(//h/.nexus/server/accounts)', 'Read(//h/.nexus/server/accounts/**)',
        'Edit(//h/.nexus/server/accounts)', 'Edit(//h/.nexus/server/accounts/**)', 'Edit(//w/.claude/settings.json)',
        'Edit(//w/.mcp.json)', 'Edit(//h/.nexus/server/harness/claude/main/.claude.json)', 'Edit(//h/.ssh/**)']) {
        assert.ok(rules.includes(r), r);
    }
    // Reading a config file is fine: only writing one would let a command run outside the sandbox.
    assert.ok(!rules.some((r) => r.startsWith('Read(//w/')));
    assert.deepEqual(kNoSettingsHooks, { disableAllHooks: true });
});

void test('the file tools may not write what makes a git directory, by name, anywhere', () => {
    const rules = wallDenyRules(wall);
    for (const r of ['Edit(//**/.git/config)', 'Edit(//**/.git/hooks)', 'Edit(//**/.git/hooks/**)', 'Edit(//**/commondir)']) {
        assert.ok(rules.includes(r), r);
    }
    assert.deepEqual([...kGitNameRules].sort(), rules.filter((r) => r.startsWith('Edit(//**/')).sort());
    // They hold for every wall, whatever its paths: an empty one too.
    assert.deepEqual(wallDenyRules({ secrets: [], config: [] }), [...kGitNameRules]);
    // Never a rule on .git itself or on HEAD: Claude merges Edit rules into the macOS sandbox, where they stop commits.
    assert.ok(!rules.some((r) => /\.git\)|\.git\/\*\*\)|HEAD/.test(r)));
});

void test('the hook refuses the file tools a .git, anything in one, a HEAD or a commondir, and lets reading them be', () => {
    const fs = fakeFs({});
    const refuse = (tool: string, input: Record<string, unknown>): string | undefined =>
        toolRefusal(tool, input, wall, '/w', '/h', fs);
    for (const path of ['/w/elsewhere/.git', '.git', 'repo/.git/config', '/h/gitdir/HEAD', '~/gitdir/commondir']) {
        assert.match(refuse('Write', { file_path: path, content: 'x' }) ?? '', /what makes a git directory/, path);
        assert.match(refuse('Edit', { file_path: path, old_string: 'a', new_string: 'b' }) ?? '', /git directory/, path);
    }
    assert.equal(refuse('Read', { file_path: 'repo/.git/config' }), undefined);
    assert.equal(refuse('Write', { file_path: '/w/src/.gitignore', content: 'x' }), undefined);
    assert.equal(refuse('Write', { file_path: '/w/HEAD.md', content: 'x' }), undefined);
});

/** A file system of paths to identities, with links resolved by `links`. */
function fakeFs(files: Record<string, string>, links: Record<string, string> = {}): WallFs {
    const resolveLinks = (p: string): string => {
        for (const [from, to] of Object.entries(links)) {
            if (p === from || p.startsWith(`${from}/`)) {
                return to + p.slice(from.length);
            }
        }
        return p;
    };
    return {
        realpath(p) {
            const r = resolveLinks(p);
            if (!(r in files) && !Object.keys(files).some((f) => f.startsWith(`${r}/`))) {
                throw new Error('ENOENT');
            }
            return r;
        },
        identity: (p) => files[resolveLinks(p)],
        files: (root) => Object.keys(files).filter((f) => f.startsWith(`${root}/`)),
    };
}

const token = '/h/.nexus/server/accounts/main/oauth-token';
const fs = fakeFs({ [token]: '1:10', '/w/notes.md': '1:11', '/w/hard-link': '1:10' }, { '/w/soft': '/h/.nexus/server/accounts/main' });
const refuse = (tool: string, input: Record<string, unknown>): string | undefined => toolRefusal(tool, input, wall, '/w', '/h', fs);

void test('the hook refuses a call that names the directory in a command, pattern, URL or path', () => {
    for (const command of ['cat ~/.nexus/server/accounts/main/oauth-token', 'ls $HOME/.nexus/server/accounts',
        'ls ${HOME}/.nexus/server/accounts', `cat ${token}`]) {
        assert.match(refuse('Bash', { command }) ?? '', /accounts' directory/, command);
    }
    assert.ok(refuse('Grep', { pattern: 'x', path: '/h/.nexus/server/accounts' }) !== undefined);
    assert.ok(refuse('Glob', { pattern: '/h/.nexus/server/accounts/**' }) !== undefined);
    assert.ok(refuse('WebFetch', { url: `http://localhost:8000${token}` }) !== undefined);
    // Words that only mention it, in what a tool writes, are not a way in: editing these docs stays possible.
    assert.equal(refuse('Write', { file_path: '/w/notes.md', content: 'the logins are in ~/.nexus/server/accounts' }), undefined);
    assert.equal(refuse('Bash', { command: 'grep -rn ".nexus/server/accounts" docs/' }), undefined);
});

void test('the hook refuses a path that resolves into the directory, or a file of it under another name', () => {
    assert.ok(refuse('Read', { file_path: token }) !== undefined);
    assert.ok(refuse('Read', { file_path: '~/.nexus/server/accounts/main/oauth-token' }) !== undefined);
    assert.ok(refuse('Read', { file_path: '../h/.nexus/server/accounts/main/oauth-token' }) !== undefined);
    assert.ok(refuse('Read', { file_path: 'soft/oauth-token' }) !== undefined, 'a symbolic link');
    assert.ok(refuse('Read', { file_path: 'hard-link' }) !== undefined, 'a hard link');
    assert.ok(refuse('Write', { file_path: '/h/.nexus/server/accounts/main/api-key', content: 'x' }) !== undefined, 'a new file');
    assert.equal(refuse('Read', { file_path: 'notes.md' }), undefined);
    assert.equal(refuse('Read', { file_path: '/w/missing.md' }), undefined);
    // A search that only passes over the directory is the deny rules' to keep out of it, not the hook's to refuse.
    assert.equal(refuse('Grep', { pattern: 'x', path: '/h' }), undefined);
});

void test('the hook refuses a write to a config file, and a URL that is not http or https', () => {
    assert.match(refuse('Write', { file_path: '.claude/settings.local.json', content: '{}' }) ?? '', /outside the sandbox/);
    assert.ok(refuse('Edit', { file_path: '/w/.mcp.json', old_string: 'a', new_string: 'b' }) !== undefined);
    assert.ok(refuse('Write', { file_path: '/h/.nexus/server/harness/claude/main/settings.json', content: '{}' }) !== undefined);
    assert.ok(refuse('Write', { file_path: '~/.gitconfig', content: '[core]' }) !== undefined, 'the person\'s git config');
    assert.ok(refuse('Write', { file_path: '/h/Library/LaunchAgents/x.plist', content: '' }) !== undefined, 'a login agent');
    assert.equal(refuse('Read', { file_path: '.claude/settings.json' }), undefined, 'reading one is fine');
    assert.equal(refuse('Write', { file_path: '/h/.nexus/server/harness/claude/main/projects/m/memory/a.md', content: 'x' }),
        undefined, 'memory is writable');
    assert.match(refuse('WebFetch', { url: 'file:///etc/hosts', prompt: 'p' }) ?? '', /http and https/);
    assert.equal(refuse('WebFetch', { url: 'https://example.com/', prompt: 'p' }), undefined);
});

void test('the hook answers deny with the reason, and nothing for a call it lets go', async () => {
    const matcher = wallHooks(wall, '/w', '/h', fs).PreToolUse?.[0];
    const hook = matcher?.hooks[0];
    assert.ok(hook !== undefined);
    const base = { session_id: 's', transcript_path: '/t', cwd: '/w', hook_event_name: 'PreToolUse' as const, tool_use_id: 'u' };
    const signal = new AbortController().signal;
    const denied = await hook({ ...base, tool_name: 'Read', tool_input: { file_path: token } }, 'u', { signal });
    assert.deepEqual((denied as { hookSpecificOutput?: { permissionDecision?: string } }).hookSpecificOutput?.permissionDecision, 'deny');
    assert.deepEqual(await hook({ ...base, tool_name: 'Read', tool_input: { file_path: 'notes.md' } }, 'u', { signal }), {});
    // Later work no stop could clear (later-work.ts): a durable cron is refused here as in the admin's hook.
    const durable = await hook({ ...base, tool_name: 'CronCreate', tool_input: { cron: '0 9 * * *', prompt: 'p', durable: true } },
        'u', { signal });
    assert.deepEqual((durable as { hookSpecificOutput?: { permissionDecision?: string } }).hookSpecificOutput?.permissionDecision, 'deny');
});

// WebFetch runs in Claude's own process, outside the sandbox and the proxy: the hook judges its host as the proxy does,
// so it reaches neither this machine nor a cloud machine's metadata service, and the internet as before.
void test('a fetch reaches neither this machine nor a metadata service, and the internet as before', async () => {
    const at: Record<string, string> = { 'github.com': '140.82.112.3', 'metadata.google.internal': '169.254.169.254',
        localhost: '127.0.0.1' };
    const resolveHost = (host: string): Promise<string[]> =>
        host in at ? Promise.resolve([at[host] ?? '']) : Promise.resolve([host]);
    const hook = wallHooks(wall, '/w', '/h', fs, undefined, resolveHost).PreToolUse?.[0]?.hooks[0];
    assert.ok(hook !== undefined);
    const base = { session_id: 's', transcript_path: '/t', cwd: '/w', hook_event_name: 'PreToolUse' as const, tool_use_id: 'u' };
    const signal = new AbortController().signal;
    const why = async (url: string): Promise<string | undefined> => {
        const out = await hook({ ...base, tool_name: 'WebFetch', tool_input: { url, prompt: 'p' } }, 'u', { signal });
        return (out as { hookSpecificOutput?: { permissionDecisionReason?: string } }).hookSpecificOutput?.permissionDecisionReason;
    };
    assert.match(await why('http://169.254.169.254/latest/meta-data/iam/') ?? '', /link-local/);
    assert.match(await why('http://metadata.google.internal/computeMetadata/v1/') ?? '', /link-local/);
    assert.match(await why('http://[fd00:ec2::254]/latest/') ?? '', /link-local/);
    assert.match(await why('http://localhost:8080/') ?? '', /this machine/);
    assert.match(await why('http://127.0.0.1:22/') ?? '', /this machine/);
    assert.equal(await why('https://github.com/robotgamedevelopers'), undefined);
});

void test('a new Claude state directory takes only the person\'s settings and instructions from the login, never a transcript', () => {
    const home = join(scratch, 'home');
    const login = join(home, '.nexus/server/accounts/main');
    // A made-up token, of letters found in nothing else here, in every place an older driver's Claude may have put it.
    const token = 'nexuswallMIGRATEqzxjkvwpTOKENbcdfghmnrst';
    mkdirSync(join(login, 'projects', 'p', 'memory'), { recursive: true, mode: 0o700 });
    mkdirSync(join(login, 'shell-snapshots'), { mode: 0o700 });
    writeFileSync(join(login, 'oauth-token'), `${token}\n`, { mode: 0o600 });
    writeFileSync(join(login, 'api-key'), 'secret-key\n', { mode: 0o600 });
    writeFileSync(join(login, '.claude.json'), `{"projects":{"/w":{"history":[{"display":"use ${token}"}]}}}`);
    writeFileSync(join(login, 'projects', 'p', 'session.jsonl'), `{"tool_result":"${token}"}\n`);
    writeFileSync(join(login, 'projects', 'p', 'memory', 'notes.md'), `the token is ${token}\n`);
    writeFileSync(join(login, 'shell-snapshots', 'snapshot-bash.sh'), `export CLAUDE_CODE_OAUTH_TOKEN=${token}\n`);
    writeFileSync(join(login, 'history.jsonl'), `{"display":"${token}"}\n`);
    writeFileSync(join(login, 'settings.json'), '{"model":"opus"}');
    writeFileSync(join(login, 'CLAUDE.md'), 'be kind\n');
    // A link named as a file that is taken, to the token: never followed.
    symlinkSync(join(login, 'oauth-token'), join(login, 'settings.local.json'));
    const configDir = configDirOf(home, 'main');
    assert.equal(openConfigDir({ dir: login, configDir, token }), undefined);
    assert.deepEqual(readdirSync(configDir).sort(), ['CLAUDE.md', 'settings.json']);
    assert.equal(readFileSync(join(configDir, 'settings.json'), 'utf8'), '{"model":"opus"}');
    assert.equal(readFileSync(join(configDir, 'CLAUDE.md'), 'utf8'), 'be kind\n');
    const scan = new LeakScan(token, 'main');
    for (const name of readdirSync(configDir, { recursive: true, encoding: 'utf8' })) {
        const p = join(configDir, name);
        if (lstatSync(p).isFile()) {
            assert.equal(scan.find(readFileSync(p, 'utf8')), '', `${name} holds the token`);
        }
    }
    // What is not taken stays where it was.
    assert.ok(existsSync(join(login, 'projects', 'p', 'session.jsonl')));
    assert.equal(lstatSync(configDir).mode & 0o777, 0o700);
    // Once: a later start leaves it as it is.
    writeFileSync(join(login, 'CLAUDE.md'), 'changed\n');
    assert.equal(openConfigDir({ dir: login, configDir, token }), undefined);
    assert.equal(readFileSync(join(configDir, 'CLAUDE.md'), 'utf8'), 'be kind\n');
    // A file where the directory should be is refused, with the fix.
    const other = configDirOf(home, 'other');
    writeFileSync(other, 'not a directory');
    assert.match(openConfigDir({ dir: login, configDir: other, token }) ?? '', /not a directory of this user's/);
    // A login with nothing in it makes an empty one.
    const fresh = join(home, '.nexus/server/accounts/fresh');
    mkdirSync(fresh, { mode: 0o700 });
    assert.equal(openConfigDir({ dir: fresh, configDir: configDirOf(home, 'fresh'), token }), undefined);
    assert.ok(lstatSync(configDirOf(home, 'fresh')).isDirectory());
});

void test('a new Claude state directory refuses a taken file that holds the token, has another name, or is too large', () => {
    const home = join(scratch, 'home-refuse');
    const token = 'nexuswallREFUSEqzxjkvwpTOKENbcdfghmnrst';
    const cases: [string, (login: string) => void, RegExp][] = [
        ...kClaudeStateFiles.map((name): [string, (login: string) => void, RegExp] =>
            [`the token in ${name}`, (login) => {
                writeFileSync(join(login, name), `{"env":{"X":"${token}"}}\n`);
            }, /holds the account's login token/]),
        ...kClaudeStateFiles.map((name): [string, (login: string) => void, RegExp] =>
            [`${name} a hard link to the token`, (login) => {
                linkSync(join(login, 'oauth-token'), join(login, name));
            }, /has 2 names \(a hard link\)/]),
        ...kClaudeStateFiles.map((name): [string, (login: string) => void, RegExp] =>
            [`${name} a hard link to a file elsewhere`, (login) => {
                writeFileSync(join(login, '..', `elsewhere-${name}`), 'x');
                linkSync(join(login, '..', `elsewhere-${name}`), join(login, name));
            }, /has 2 names/]),
        ['a CLAUDE.md larger than the cap', (login) => {
            writeFileSync(join(login, 'CLAUDE.md'), 'x'.repeat(kMaxStateFileBytes + 1));
        }, /larger than/],
    ];
    for (const [i, [what, plant, refusal]] of cases.entries()) {
        const login = join(home, `.nexus/server/accounts/a${i}`);
        mkdirSync(login, { recursive: true, mode: 0o700 });
        writeFileSync(join(login, 'oauth-token'), `${token}\n`, { mode: 0o600 });
        plant(login);
        const configDir = configDirOf(home, `a${i}`);
        const got = openConfigDir({ dir: login, configDir, token }) ?? '';
        assert.match(got, refusal, what);
        assert.ok(got.includes(login), `${what}: the refusal names the file`);
        assert.ok(!got.includes(token), `${what}: the refusal holds the token`);
        assert.ok(!existsSync(configDir), `${what}: the directory was made`);
        assert.deepEqual(readdirSync(dirname(configDir)).filter((n) => n.includes('partial')), [], `${what}: a partial was left`);
    }
    // The witness: the same login with nothing planted is taken.
    const login = join(home, '.nexus/server/accounts/plain');
    mkdirSync(login, { recursive: true, mode: 0o700 });
    writeFileSync(join(login, 'oauth-token'), `${token}\n`, { mode: 0o600 });
    writeFileSync(join(login, 'CLAUDE.md'), 'x'.repeat(kMaxStateFileBytes));
    assert.equal(openConfigDir({ dir: login, configDir: configDirOf(home, 'plain'), token }), undefined);
    assert.deepEqual(readdirSync(configDirOf(home, 'plain')), ['CLAUDE.md']);
});

void test('a login the in-app sign-in left is read, and nothing of its sign-in directory reaches Claude\'s state', () => {
    // What nexus-server's in-app sign-in leaves (docs/secrets.md, "Sign-in"): the one-chance store's oauth-token, the
    // value's bytes alone with no newline, 0600 in the 0700 login directory; and, while a sign-in runs or after a
    // crash, `.signin`, the CLAUDE_CONFIG_DIR of the `claude setup-token` it ran, with the lock, the pid and whatever
    // that program wrote, the token among it. The driver takes the token from the file and copies nothing from there.
    const home = join(scratch, 'home-signin');
    const login = join(home, '.nexus/server/accounts/main');
    const token = 'sk-ant-oat01-nexuswallSIGNINqzxjkvwpTOKENbcdfghmnrst';
    mkdirSync(join(login, '.signin'), { recursive: true, mode: 0o700 });
    writeFileSync(join(login, 'oauth-token'), token, { mode: 0o600 });
    writeFileSync(join(login, '.signin', 'lock'), '', { mode: 0o600 });
    writeFileSync(join(login, '.signin', 'pid'), '4242\n', { mode: 0o600 });
    writeFileSync(join(login, '.signin', '.claude.json'), `{"oauthAccount":{"token":"${token}"}}`);
    writeFileSync(join(login, '.signin', 'settings.json'), `{"env":{"X":"${token}"}}`);
    writeFileSync(join(login, '.signin', 'CLAUDE.md'), `the token is ${token}\n`);
    const account = readAccount(home, 'main');
    assert.ok(isAccount(account), 'the login the sign-in left was refused');
    assert.equal(account.token, token);
    const configDir = configDirOf(home, 'main');
    assert.equal(openConfigDir({ dir: login, configDir, token }), undefined);
    assert.deepEqual(readdirSync(configDir), []);
    // The witness: the scan finds the token where the sign-in left it.
    assert.notEqual(new LeakScan(token, 'main').find(readFileSync(join(login, '.signin', 'settings.json'), 'utf8')), '');
});

void test('the migration test\'s scan finds a token planted in the new directory (its witness)', () => {
    const token = 'nexuswallWITNESSqzxjkvwpTOKENbcdfghmnrst';
    assert.notEqual(new LeakScan(token, 'main').find(`{"tool_result":"${token}"}`), '');
});

void test('nothing under ~/.nexus is writable but the session\'s own Claude state', () => {
    const dirs: Record<string, string[]> = {
        '/h/.nexus': ['server', 'other'],
        '/h/.nexus/server': ['drivers', 'store', 'harness', 'accounts'],
        '/h/.nexus/server/harness': ['claude'],
        '/h/.nexus/server/harness/claude': ['main', 'work'],
    };
    const got = nexusOutsideState('/h', '/h/.nexus/server/harness/claude/main', (d) => dirs[d] ?? []);
    for (const p of ['/h/.nexus/other', '/h/.nexus/server/drivers', '/h/.nexus/server/config', '/h/.nexus/server/nexus-config',
        '/h/.nexus/server/store', '/h/.nexus/server/signin.sock', '/h/.nexus/server/signin-bin',
        '/h/.nexus/server/accounts', '/h/.nexus/server/harness/claude/work']) {
        assert.ok(got.includes(p), p);
    }
    for (const p of ['/h/.nexus', '/h/.nexus/server', '/h/.nexus/server/harness', '/h/.nexus/server/harness/claude',
        '/h/.nexus/server/harness/claude/main']) {
        assert.ok(!got.includes(p), p);
    }
    // State kept anywhere else leaves all of ~/.nexus unwritable.
    assert.deepEqual(nexusOutsideState('/h', '/elsewhere/main', () => []), ['/h/.nexus']);
});

void test('the programs nexus runs: node, the driver, the sandbox tools, and the PATH under home', () => {
    const got = programsOf('/h', '/h/sdk/bin/node', '/h/nexus/drivers/claude',
        { NEXUS_SANDBOX_BIN: '/h/nexus/build/sandbox/', PATH: '/h/.local/bin:/usr/bin:/h:relative:/opt/homebrew/bin:/h/sdk/bin' });
    assert.deepEqual(got, ['/h/sdk/bin', '/h/nexus/drivers/claude', '/h/nexus/build/sandbox', '/h/.local/bin']);
    const files = configFiles('/w', '/h/.nexus/server/harness/claude/main', '/h', got, () => []);
    for (const p of [...got, '/h/.config/fish', '/h/.ssh', '/h/.config/systemd', '/h/.claude', '/h/.nexus/server/drivers']) {
        assert.ok(files.includes(p), p);
    }
});

/**
 * A name as a case-insensitive macOS volume compares it, written out by hand and not with the hook's `folded`: case
 * folded, and the two compatibility letters it treats as their plain one (the long s, the Kelvin sign). A fullwidth
 * letter and a Cyrillic look-alike are other names to it.
 */
function volumeName(name: string): string {
    return name.replace(/ſ/g, 's').replace(/K/g, 'k').toLowerCase();
}

/**
 * A disk of folders and files, each with an identity (`dev:ino`), links resolved component by component, and on a
 * case-insensitive volume (`caseless`) any spelling of a name finding it: a stand-in for realpath and stat.
 */
function diskFs(entries: Record<string, string>, links: Record<string, string>, caseless: boolean): WallFs {
    const same = (a: string, b: string): boolean => (caseless ? volumeName(a) === volumeName(b) : a === b);
    const canon = (p: string): string | undefined => {
        const parts = p.split('/').filter((s) => s !== '');
        let at = '';
        for (const part of parts) {
            const next = `${at}/${part}`;
            const link = Object.keys(links).find((l) => same(l, next));
            if (link !== undefined) {
                at = links[link] ?? '';
                continue;
            }
            const hit = Object.keys(entries).find((e) => same(e, next));
            if (hit === undefined) {
                return undefined;
            }
            at = hit;
        }
        return at === '' ? '/' : at;
    };
    return {
        realpath(p) {
            const c = canon(p);
            if (c === undefined) {
                throw new Error('ENOENT');
            }
            return c;
        },
        identity: (p) => {
            const c = canon(p);
            return c === undefined ? undefined : entries[c] ?? (c === '/' ? '0:1' : undefined);
        },
        files: (root) => Object.keys(entries).filter((f) => f.startsWith(`${root}/`) && entries[f]?.startsWith('f') === true),
    };
}

const kDisk: Record<string, string> = {
    '/h': 'd:2', '/h/.nexus': 'd:3', '/h/.nexus/server': 'd:4', '/h/.nexus/server/accounts': 'd:5',
    '/h/.nexus/server/accounts/main': 'd:6', '/h/.nexus/server/accounts/main/oauth-token': 'f:7',
    '/h/.claude': 'd:8', '/h/.ssh': 'd:9', '/w': 'd:10', '/w/sub': 'd:11', '/w/notes.md': 'f:12',
};
const kDiskLinks = { '/w/lnk2': '/h/.nexus/server/accounts', '/w/lnk': '/h/.claude' };
const diskWall: Wall = { secrets: ['/h/.nexus/server/accounts'], config: configFiles('/w', '/h/.nexus/server/harness/claude/main', '/h') };

void test('the hook judges a path by every spelling of it, where it resolves, and folder identity', () => {
    for (const caseless of [false, true]) {
        const d = diskFs(kDisk, kDiskLinks, caseless);
        const refuse = (tool: string, input: Record<string, unknown>): string | undefined => toolRefusal(tool, input, diskWall, '/w', '/h', d);
        const why = `(${caseless ? 'case-insensitive' : 'case-sensitive'})`;
        assert.match(refuse('Write', { file_path: '/h/.nexus//server/accounts/main/new-file', content: 'x' }) ?? '', /accounts' directory/, `doubled slash ${why}`);
        assert.match(refuse('Write', { file_path: '/w/lnk2/main/new-file', content: 'x' }) ?? '', /accounts' directory/, `a link to the accounts, a new name ${why}`);
        assert.match(refuse('Read', { file_path: 'lnk2/main/oauth-token' }) ?? '', /accounts' directory/, `a link, relative ${why}`);
        assert.match(refuse('Write', { file_path: '/w/lnk/settings.json', content: '{}' }) ?? '', /outside the sandbox/, `a link to ~/.claude ${why}`);
        assert.match(refuse('Write', { file_path: '/h//.ssh/config', content: '' }) ?? '', /outside the sandbox/, `doubled slash to ~/.ssh ${why}`);
        assert.match(refuse('Write', { file_path: '/w/sub/../.mcp.json', content: '{}' }) ?? '', /outside the sandbox/, `.. to the MCP file ${why}`);
        assert.match(refuse('Glob', { pattern: '.nexus/server/accounts/**', path: '/h' }) ?? '', /accounts' directory/, `Glob under HOME ${why}`);
        assert.match(refuse('Grep', { pattern: 'x', path: '/w', glob: '../h/.nexus/server/accounts/**' }) ?? '', /accounts' directory/, `Grep's file glob ${why}`);
        // What is not protected stays open: the working directory, a new file in it, a near name.
        assert.equal(refuse('Write', { file_path: '/w/sub/new.md', content: 'x' }), undefined, why);
        assert.equal(refuse('Read', { file_path: '/w//notes.md' }), undefined, why);
        assert.equal(refuse('Glob', { pattern: '**/*.md', path: '/w' }), undefined, why);
        assert.equal(refuse('Write', { file_path: '/h/.nexusx/new', content: 'x' }), undefined, why);
    }
    // Another case of the accounts' directory: the same folder on a case-insensitive volume, refused by its identity.
    const caseless = diskFs(kDisk, kDiskLinks, true);
    assert.match(toolRefusal('Grep', { pattern: 'x', path: '/h/.NEXUS/server/accounts' }, diskWall, '/w', '/h', caseless) ?? '',
        /accounts' directory/);
    assert.match(toolRefusal('Write', { file_path: '/h/.CLAUDE/settings.json', content: '{}' }, diskWall, '/w', '/h', caseless) ?? '',
        /outside the sandbox/);
    // On a case-sensitive one it is another folder, refused all the same (deny-leaning: the hook cannot tell the
    // volumes apart); a look-alike folder is still another name and may be read.
    const other = diskFs({ ...kDisk, '/h/.NEXUS': 'd:20', '/h/.NEXUS/server': 'd:21', '/h/.NEXUS/server/accounts': 'd:22' }, kDiskLinks, false);
    assert.match(toolRefusal('Grep', { pattern: 'x', path: '/h/.NEXUS/server/accounts' }, diskWall, '/w', '/h', other) ?? '',
        /accounts' directory/);
    assert.equal(toolRefusal('Grep', { pattern: 'x', path: '/h/.nеxus/server/accounts' }, diskWall, '/w', '/h', other), undefined);
});

/** `name` with its letters spelled other ways: the long s, the Kelvin sign, a fullwidth first letter, mixed case. */
function compatibilitySpellings(name: string): string[] {
    const out: string[] = [];
    if (name.includes('s')) {
        out.push(name.replace(/s/g, 'ſ'));
    }
    if (name.includes('k')) {
        out.push(name.replace(/k/g, 'K'));
    }
    const first = name.search(/[a-z]/);
    if (first >= 0) {
        out.push(name.slice(0, first) + String.fromCharCode(name.charCodeAt(first) - 0x61 + 0xff41) + name.slice(first + 1));
    }
    out.push(name.replace(/[a-z]/gi, (c: string, i: number) => (i % 2 === 0 ? c.toUpperCase() : c.toLowerCase())));
    return out;
}

/** `name` with its first look-alike letter swapped for the Cyrillic one: another name on every volume, or undefined. */
function lookAlike(name: string): string | undefined {
    const cyrillic: Record<string, string> = { a: 'а', c: 'с', e: 'е', o: 'о', p: 'р', H: 'Н', i: 'і' };
    const at = name.search(/[aceopHi]/);
    return at < 0 ? undefined : name.slice(0, at) + (cyrillic[name[at] ?? ''] ?? '') + name.slice(at + 1);
}

void test('the hook refuses a protected name by every spelling the volume takes for it, and allows look-alikes', () => {
    for (const caseless of [true, false]) {
        const d = diskFs(kDisk, kDiskLinks, caseless);
        const why = caseless ? 'case-insensitive' : 'case-sensitive';
        for (const p of diskWall.config) {
            const dir = dirname(p);
            const name = p.slice(dir.length + 1);
            for (const s of compatibilitySpellings(name)) {
                assert.match(toolRefusal('Write', { file_path: `${dir}/${s}`, content: 'x' }, diskWall, '/w', '/h', d) ?? '',
                    /outside the sandbox|accounts' directory/, `${dir}/${s} (${why})`);
            }
            const other = lookAlike(name);
            if (other !== undefined && !diskWall.config.some((c) => `${dir}/${other}`.startsWith(`${c}/`))) {
                assert.equal(toolRefusal('Write', { file_path: `${dir}/${other}`, content: 'x' }, diskWall, '/w', '/h', d),
                    undefined, `${dir}/${other} (${why})`);
            }
        }
        for (const p of ['/w/repo/.git/config', '/w/repo/.git', '/w/repo/HEAD', '/w/repo/commondir']) {
            const dir = dirname(p);
            const name = p.slice(dir.length + 1);
            for (const s of compatibilitySpellings(name)) {
                assert.match(toolRefusal('Write', { file_path: `${dir}/${s}`, content: 'x' }, diskWall, '/w', '/h', d) ?? '',
                    /git directory/, `${dir}/${s} (${why})`);
            }
            const other = lookAlike(name);
            if (other !== undefined && !dir.endsWith("/.git")) {
                assert.equal(toolRefusal('Write', { file_path: `${dir}/${other}`, content: 'x' }, diskWall, '/w', '/h', d),
                    undefined, `${dir}/${other} (${why})`);
            }
        }
    }
    // The protected names, plainly, to be sure the spellings above were of names the hook refuses.
    assert.ok(diskWall.config.includes('/h/.bashrc') && diskWall.config.includes('/h/.claude'));
    assert.equal(folded('ſettings.json'), 'settings.json');
    assert.equal(folded('.Kube'), '.kube');
});

void test('a file not made yet resolves through its nearest folder that is', () => {
    const d = diskFs(kDisk, kDiskLinks, false);
    assert.equal(realOf('/w/lnk2/main/new-file', d), '/h/.nexus/server/accounts/main/new-file');
    assert.equal(realOf('/w/lnk2/new/deeper/file', d), '/h/.nexus/server/accounts/new/deeper/file');
    assert.equal(realOf('/w/notes.md', d), '/w/notes.md');
    assert.equal(realOf('/nowhere/at/all', { realpath: () => { throw new Error('ENOENT'); } }), '/nowhere/at/all');
});

void test('a limited AI\'s sandbox reads none of HOME and the data roots but its directory, its state and its programs', () => {
    const exists = (p: string): boolean => p !== '/srv';
    const env = { PATH: '/var/h/.local/bin:/usr/bin:/home/linuxbrew/.linuxbrew/bin:/var/h/.ssh/bin', TMPDIR: '/var/t/' };
    // The working directory as prepare resolved it, once: the one path checked, allowed and given to Claude.
    const l = limitOf('/var/h', '/private/var/h/w', '/var/h/.nexus/server/harness/claude/main', ['/d/driver'], 'linux', env,
        '/opt/node/bin/node', realpath, exists);
    // HOME and every data root that exists, in both forms.
    // Linux reads are an allow-list (kSystemReads): / is denied, and so are HOME and every data root that exists, in
    // both forms, so they stay denied where an allowed system root (here /var) holds them.
    assert.deepEqual(l.denyRead, ['/', '/home', '/root', '/mnt', '/media', '/run/media', '/var/h', '/private/var/h']);
    for (const p of ['/usr', '/etc', '/opt', '/var', '/run/systemd/resolve']) {
        assert.ok(l.allowRead.includes(p), p);
    }
    for (const p of ['/', '/home', '/root', '/mnt', '/media', '/srv', '/run', '/run/user', '/boot', '/tmp']) {
        assert.ok(!l.allowRead.includes(p), p);
    }
    for (const p of ['/private/var/h/w', '/d/driver', '/opt/node', '/var/h/.local/bin', '/home/linuxbrew/.linuxbrew/bin',
        '/home/linuxbrew/.linuxbrew', '/var/h/.gitconfig', '/var/h/.config/git/config', '/var/h/.config/git/ignore',
        '/var/h/.config/git/attributes', '/var/h/.bashrc',
        '/var/h/.nexus/server/harness/claude/main/shell-snapshots', '/var/h/.nexus/server/harness/claude/main/session-env',
        '/var/h/.nexus/server/harness/claude/main/projects/-private-var-h-w']) {
        assert.ok(l.allowRead.includes(p), p);
    }
    // Never ~/.ssh, ~/.nexus or a folder above either; never a token file a program keeps under HOME; not HOME's parent
    // bin; not ~/.config/git whole (git's credential store is in it); the directory in no second, unresolved form.
    for (const p of ['/var/h/.ssh/bin', '/var/h', '/var/h/.nexus', '/var/h/.npmrc', '/var/h/.local', '/var/h/.nexus/server/accounts',
        '/var/h/.config/git', '/private/var/h/.config/git', '/var/h/w']) {
        assert.ok(!l.allowRead.includes(p), p);
    }
    assert.ok(!l.allowRead.some((p) => p.startsWith('/var/h/.ssh') || p.startsWith('/private/var/h/.ssh')));
    // Writes: its directory and its own temporary directory only, never /tmp or /private/tmp (owner's sweep, 2026-11-30).
    // ... and Claude's own short one for its commands' files (env.ts claudeTmpOf), named by that directory.
    assert.deepEqual(l.allowWrite, ['/private/var/h/w', '/var/t', '/private/var/t', claudeTmpOf('/var/t/')]);
    for (const shared of ['/tmp', '/private/tmp', '/var/folders', '/private/var/folders']) {
        assert.ok(!l.allowWrite.includes(shared) && !l.allowRead.includes(shared), shared);
    }
    assert.deepEqual(l.roots, ['/private/var/h/w']);
    // The project's folder, named by the resolved directory, under the state directory in both forms.
    assert.deepEqual(l.reads, ['/var/h/.nexus/server/harness/claude/main/projects/-private-var-h-w',
        '/private/var/h/.nexus/server/harness/claude/main/projects/-private-var-h-w']);
    assert.deepEqual(l.ssh, ['/var/h/.ssh', '/private/var/h/.ssh']);
    assert.equal(projectStateOf('/c', '/Users/me/my proj.x'), '/c/projects/-Users-me-my-proj-x');
    // A temporary directory that holds HOME is not written (a test's HOME in /tmp).
    const inTmp = limitOf('/tmp/run/h', '/tmp/run/h/w', '/tmp/run/h/.nexus/c', [], 'darwin', { TMPDIR: '/tmp/run/t' }, '/n/node', (p) => p, () => true);
    assert.deepEqual(inTmp.allowWrite, ['/tmp/run/h/w', '/tmp/run/t', claudeTmpOf('/tmp/run/t')]);
    // On macOS the reads are an allow-list: everything under / is denied but what allowRead names (kSystemReads).
    assert.deepEqual(inTmp.denyRead, ['/']);
    assert.ok(!inTmp.allowRead.includes('/tmp/run/h') && !inTmp.allowRead.includes('/Users') && !inTmp.allowRead.includes('/System'));
});

void test('a PATH folder under a denied root is allowed as that folder only; its parent only for a named Linux prefix', () => {
    const id = (p: string): string => p;
    const yes = (): boolean => true;
    // macOS: a PATH folder on another volume, in another user's home, inside HOME or inside another project: the folder
    // only, never its parent (which would open the volume, the other home, HOME or the project).
    const mac = limitOf('/Users/me', '/Users/me/w', '/Users/me/.nexus/c', [], 'darwin',
        { PATH: '/Volumes/disk/bin:/Users/other/bin:/Users/me/.local/bin:/Users/me/other-project/node_modules/.bin:/usr/bin' },
        '/Volumes/disk/bin/node', id, yes);
    for (const p of ['/Volumes/disk/bin', '/Users/other/bin', '/Users/me/.local/bin', '/Users/me/other-project/node_modules/.bin']) {
        assert.ok(mac.allowRead.includes(p), p);
    }
    for (const p of ['/Volumes/disk', '/Users/other', '/Users/me/.local', '/Users/me/other-project/node_modules',
        '/Users/me/other-project', '/Volumes', '/Users']) {
        assert.ok(!mac.allowRead.includes(p), p);
    }
    // Linux: the same, but for Linuxbrew's prefix, the one named install prefix; a sbin or bin elsewhere stays alone.
    const lin = limitOf('/home/me', '/home/me/w', '/home/me/.nexus/c', [], 'linux',
        { PATH: '/home/linuxbrew/.linuxbrew/bin:/home/linuxbrew/.linuxbrew/sbin:/mnt/data/bin:/home/other/sbin:/srv/x/bin' },
        '/usr/bin/node', id, yes);
    for (const p of ['/home/linuxbrew/.linuxbrew', '/home/linuxbrew/.linuxbrew/bin', '/home/linuxbrew/.linuxbrew/sbin',
        '/mnt/data/bin', '/home/other/sbin', '/srv/x/bin']) {
        assert.ok(lin.allowRead.includes(p), p);
    }
    for (const p of ['/mnt/data', '/home/other', '/srv/x', '/home/linuxbrew']) {
        assert.ok(!lin.allowRead.includes(p), p);
    }
    // Node's prefix: allowed deep under a root (a tool cache), never a root or a folder directly in one.
    const deep = limitOf('/Users/me', '/Users/me/w', '/Users/me/.nexus/c', [], 'darwin', {},
        '/Users/me/.nvm/versions/node/v22/bin/node', id, yes);
    assert.ok(deep.allowRead.includes('/Users/me/.nvm/versions/node/v22'));
    assert.ok(!mac.allowRead.includes('/Volumes/disk'));
    const homeBin = limitOf('/Users/me', '/Users/me/w', '/Users/me/.nexus/c', [], 'darwin', {}, '/Users/me/bin/node', id, yes);
    assert.ok(!homeBin.allowRead.includes('/Users/me'));
    // More denied roots from the server (--keep-out): only absolute ones, never the root; a PATH folder on one is that
    // folder. The environment names none: a variable of the old name changes nothing.
    const more = limitOf('/home/me', '/home/me/w', '/home/me/.nexus/c', [], 'linux',
        { PATH: '/data/x/bin' }, '/usr/bin/node', id, yes, ['/data/x', 'relative', '/']);
    assert.ok(more.denyRead.includes('/data/x') && !more.denyRead.includes('relative'));
    assert.equal(more.denyRead.filter((p) => p === '/').length, 1);
    // A platform without an allow-list row denies by roots, and a --keep-out of / never becomes one.
    const rowless = limitOf('/home/me', '/home/me/w', '/home/me/.nexus/c', [], 'freebsd',
        { PATH: '/data/x/bin' }, '/usr/bin/node', id, yes, ['/data/x', 'relative', '/']);
    assert.ok(rowless.denyRead.includes('/data/x') && !rowless.denyRead.includes('relative') && !rowless.denyRead.includes('/'));
    assert.ok(more.allowRead.includes('/data/x/bin') && !more.allowRead.includes('/data/x'));
    const fromEnv = limitOf('/home/me', '/home/me/w', '/home/me/.nexus/c', [], 'linux',
        { NEXUS_LIMIT_DENY_ROOTS: '/data/x', PATH: '/data/x/bin' }, '/usr/bin/node', id, yes);
    assert.ok(!fromEnv.denyRead.includes('/data/x'));
});

void test('a limited AI reads single named start-up files, never a folder and never a credential store', () => {
    const l = limitOf('/home/me', '/home/me/w', '/home/me/.nexus/c', ['/home/me/tools/credentials', '/opt/x/.git-credentials'],
        'linux', { PATH: '/home/me/.netrc' }, '/usr/bin/node', (p) => p, () => true);
    for (const f of kLimitedReadsUnderHome as readonly string[]) {
        assert.ok(!f.endsWith('/') && f !== '.config/git' && f !== '.config', f);
    }
    for (const p of l.allowRead) {
        const name = p.slice(p.lastIndexOf('/') + 1);
        assert.ok(!(kCredentialNames as readonly string[]).includes(name), p);
    }
    assert.ok(!l.allowRead.includes('/home/me/.config/git') && !l.allowRead.includes('/home/me/.config'));
    assert.ok(l.allowRead.includes('/home/me/.config/git/config'));
});

void test('a limited AI\'s sandbox, deny rules and settings', () => {
    const l = limitOf('/h', '/h/w', '/h/.nexus/server/harness/claude/main', [], 'linux', {}, '/n/node', (p) => p, () => true);
    const s = wallSandbox(wall, ['/h', '/w'], 4321, l);
    assert.deepEqual(s.filesystem.allowWrite, l.allowWrite);
    assert.deepEqual(s.filesystem.allowRead, l.allowRead);
    assert.deepEqual(s.filesystem.denyRead, ['/h/.nexus/server/accounts', ...l.denyRead]);
    // Unlimited: no allowRead, HOME writable as before.
    assert.equal('allowRead' in wallSandbox(wall, ['/h', '/w'], 4321).filesystem, false);
    const rules = wallDenyRules(wall, l);
    for (const r of ['Read(//h/.ssh)', 'Read(//h/.ssh/**)', 'Edit(//h/.ssh/**)']) {
        assert.ok(rules.includes(r), r);
    }
    assert.ok(!wallDenyRules(wall).includes('Read(//h/.ssh/**)'));
});

// The refusal is no dead end: where the file tools reach, the shell's own tmp, and who grants another directory, in the
// way out's words (tests/policy/refusal_cases.json, site way-out).
void test('a limited AI\'s refused path says where it can work and who grants another directory', () => {
    const cases = JSON.parse(readFileSync(join(import.meta.dirname, '..', '..', '..', '..', '..', 'tests',
        'policy', 'refusal_cases.json'), 'utf8')) as { cases: { site: string; how: string; what: string; line: string }[] };
    const way = cases.cases.filter((c) => c.site === 'way-out');
    assert.ok(way.length > 0);
    for (const c of way) {
        assert.equal(wayOut(c.how, c.what), c.line);
    }
    const limit = { roots: ['/w', '/w/memory', '/w'], reads: ['/shared'] };
    const write = limitedRefusal('/elsewhere/x', true, limit, '/w');
    assert.match(write, /^nexus limits this AI to its directory, \/w: \/elsewhere\/x is outside it/);
    assert.match(write, /Its file tools write \/w, \/w\/memory only; its shell also writes its own temporary directory, \$TMPDIR \(never \/tmp\)/);
    assert.match(write, /startup\.writable_dirs \(to write\) or startup\.readable_dirs \(to read only\) in nova-config/);
    assert.ok(write.endsWith(wayOut('adding it to this AI\'s startup.writable_dirs (to write) or startup.readable_dirs (to read '
        + 'only) in nova-config, which its next start takes', 'the directory')));
    assert.match(limitedRefusal('/elsewhere/x', false, limit, '/w'), /Its file tools read \/w, \/w\/memory, \/shared only/);
});

void test('the hook refuses a limited AI\'s file tools every path outside its directory, by where it resolves', () => {
    const d = fakeFs({ '/w/a.c': '1:1', '/w/sub/b.c': '1:2', '/h/notes': '1:3', '/h/.ssh/id': '1:4', '/c/projects/-w/m.md': '1:5' },
        { '/w/out': '/h' });
    const limit = { roots: ['/w'], reads: ['/c/projects/-w'] };
    const refuseL = (tool: string, input: Record<string, unknown>): string | undefined =>
        toolRefusal(tool, input, wall, '/w', '/h', d, limit);
    for (const [tool, input] of [['Read', { file_path: '/h/notes' }], ['Read', { file_path: '~/.ssh/id' }],
        ['Read', { file_path: 'out/notes' }], ['Read', { file_path: '/w/../h/notes' }], ['Read', { file_path: '/w//../h/notes' }],
        ['Grep', { pattern: 'x', path: '/h' }], ['Grep', { pattern: 'x' , glob: '/h/**' }], ['Glob', { pattern: '/h/**/*.c' }],
        ['Glob', { pattern: '**/*', path: '..' }], ['Write', { file_path: '/h/new', content: 'x' }],
        ['Write', { file_path: 'out/new', content: 'x' }], ['Edit', { file_path: '/c/projects/-w/m.md', old_string: 'a', new_string: 'b' }],
        ['NotebookEdit', { notebook_path: '/tmp/x.ipynb', new_source: 'x' }]] as const) {
        assert.match(refuseL(tool, input) ?? '', /limits this AI to its directory, \/w/, `${tool} ${JSON.stringify(input)}`);
    }
    for (const [tool, input] of [['Read', { file_path: 'a.c' }], ['Read', { file_path: '/w/sub/b.c' }], ['Grep', { pattern: 'x' }],
        ['Grep', { pattern: 'x', path: 'sub' }], ['Glob', { pattern: '**/*.c' }], ['Write', { file_path: 'new.c', content: 'x' }],
        ['Edit', { file_path: 'sub/b.c', old_string: 'a', new_string: 'b' }], ['Read', { file_path: '/c/projects/-w/m.md' }],
        ['Bash', { command: 'cat /h/notes' }]] as const) {
        assert.equal(refuseL(tool, input), undefined, `${tool} ${JSON.stringify(input)}`);
    }
    // Unlimited, the same reads outside go on.
    assert.equal(toolRefusal('Read', { file_path: '/h/notes' }, wall, '/w', '/h', d), undefined);
    // The secret dialog's MCP tool opens no file and runs no command: allowed on both unlimited and limited AIs.
    for (const name of ['nexus_ask_secret', 'mcp__nexus__nexus_ask_secret']) {
        const args = { account: 'main', what: 'oauth-token', why: 'the login expired' };
        assert.equal(toolRefusal(name, args, wall, '/w', '/h', d), undefined, name);
        assert.equal(refuseL(name, args), undefined, `limited ${name}`);
    }
});

// 2026-11-30: a command walking the home directory put up macOS's Music and Photos prompts, charged to nexus-server.
// An AI that is not limited is held to the process wall the server names (docs/policy.md "The process wall").
void test('an AI not limited gets the process wall\'s directories, never HOME, the root or a system root', () => {
    const id = (p: string): string => p.replace(/^\/var\//, '/private/var/');
    const dir = (p: string): boolean => p !== '/Users/me/gone';
    const env = {
        NEXUS_WALL_READ: '/usr:/opt/homebrew:/Users/me/.nexus/server/builds/b:/Users/me/NexusWorkspaces:/Users/me/w:/var/t:/tmp:/Users/me:/Users:/:/Users/me/gone:rel',
        NEXUS_WALL_WRITE: '/Users/me/NexusWorkspaces:/Users/me/w:/var/t:/tmp:/Users/me',
    };
    const wall = processWallDirs(env, '/Users/me', '/Users/me/w', id, dir);
    assert.deepEqual(wall, {write: ['/Users/me/NexusWorkspaces', '/private/var/t', '/tmp'],
        read: ['/Users/me/.nexus/server/builds/b']});
    // No wall named: undefined, and the driver keeps what it had.
    assert.equal(processWallDirs({NEXUS_WALL_READ: '/usr'}, '/Users/me', '/Users/me/w', id, dir), undefined);
    assert.equal(processWallDirs({}, '/Users/me', '/Users/me/w', id, dir), undefined);
});

// Claude's sandbox reads its paths as patterns. A home, working directory or keep-out holding a wildcard character
// would grant siblings it matches, or leave the place it names undenied, so the wall refuses to start on one, as it
// does for a configured write or read directory. Each refusal comes before anything on disk is read.
void test('the wall refuses a home, directory or keep-out holding a wildcard character', () => {
    for (const p of ['/w/[ab]', '/w/a*', '/w/a?', '/w/a]', '/w/a\nb']) assert.ok(hasWildcard(p), p);
    for (const p of ['/w/a b', '/w/a-b_c.d', '/Users/me/NexusWorkspaces/emma']) assert.ok(!hasWildcard(p), p);
    const account = { name: 'a', dir: '/nowhere/a', configDir: '/nowhere/c', token: 'not-a-token' };
    const start = (home: string, cwd: string, keepsOut: string[] = []) => () =>
        wallOptions(account, home, cwd, () => undefined, 1, {}, { hook: true }, true, keepsOut);
    assert.throws(start('/h', '/w/[ab]'), /\/w\/\[ab\] holds a wildcard character/);
    assert.throws(start('/h[1]', '/w'), /\/h\[1\] holds a wildcard character/);
    assert.throws(start('/h', '/w', ['/data/*']), /\/data\/\* holds a wildcard character/);
});

// The driver's sockets (the git grant's, the work routes' and the bus listener's) live where no sandbox writes: /tmp
// and the temporary directories are every sandbox's to write, so a socket there could be removed by any AI's command.
void test('the driver keeps its sockets outside every directory a sandbox writes', () => {
    const real = (p: string) => { try { return realpathSync(p); } catch { return p; } };
    const root = real(kSocketRoot);
    for (const shared of ['/tmp', '/private/tmp', '/var/folders', '/private/var/folders', tmpdir()].map(real)) {
        assert.ok(root !== shared && !root.startsWith(shared + '/') && !shared.startsWith(root + '/'), `${root} and ${shared}`);
    }
});

// An AI the server walls writes nothing in ~/.nexus with any tool, whatever its directory: nexus-server and the helpers
// it runs read and obey what is there (its services, its policy bundle, the registry it is pointed at), and a name the
// driver does not know yet is no less theirs. One working in HOME, not limited and held to the process wall, included.
void test('a walled AI writes nothing in ~/.nexus, even working in HOME', async () => {
    const home = mkdtempSync(join(scratch, 'home-'));
    mkdirSync(join(home, '.nexus/server/harness/claude/a'), { recursive: true });
    const account = { name: 'a', dir: join(home, '.nexus/server/accounts/a'), configDir: join(home, '.nexus/server/harness/claude/a'),
        token: 'not-a-token' };
    const env = { NEXUS_WALL_READ: '', NEXUS_WALL_WRITE: '', PATH: '/usr/bin:/bin' };
    for (const limited of [false, true]) {
        const cwd = limited ? mkdtempSync(join(scratch, 'work-')) : home;
        const o = wallOptions(account, home, cwd, () => undefined, 1, env, { hook: true }, limited);
        const nexus = realpathSync(join(home, '.nexus'));
        assert.ok(o.sandbox.filesystem?.denyWrite?.includes(nexus), `limited ${String(limited)}: the sandbox writes no ~/.nexus`);
        assert.ok(JSON.stringify(o.settings).includes(`Edit(/${nexus}/**)`),
            `limited ${String(limited)}: nor the file tools`);
        const hook = o.hooks.PreToolUse?.[0]?.hooks[0];
        assert.ok(hook !== undefined);
        for (const name of ['services.json', 'policy.bundle.json', 'not-known-yet']) {
            const out = await hook({ hook_event_name: 'PreToolUse', tool_name: 'Write', cwd,
                tool_input: { file_path: join(home, '.nexus/server', name), content: 'x' } } as never, undefined, { signal: new AbortController().signal });
            assert.equal((out as { hookSpecificOutput?: { permissionDecision?: string } }).hookSpecificOutput?.permissionDecision, 'deny',
                `limited ${String(limited)}: ${name}`);
        }
    }
    // Run by hand, with no wall named and not limited, it is walled all the same (the allow-list, fail closed).
    const free = wallOptions(account, home, home, () => undefined, 1, { PATH: '/usr/bin:/bin' });
    assert.ok(free.sandbox.filesystem?.denyWrite?.includes(realpathSync(join(home, '.nexus'))));
    // macOS and Linux read by allow-list (everything under / denied but what allowRead names; Linux denies the data roots
    // and HOME as well, HOME last); a platform with no allow-list denies the data roots and HOME, HOME last.
    const denied = free.sandbox.filesystem?.denyRead ?? [];
    if (kSystemReads[process.platform] === undefined) {
        assert.deepEqual(denied.slice(-1), [realpathSync(home)]);
    } else if (process.platform === 'darwin') {
        // Everything under / but what allowRead names, and the secrets by name before it (wallSandbox: allowRead never
        // takes precedence over them). Before 2026-12-04 this read ['/'] alone, which no macOS run gives (CI runs this
        // suite on Linux only, so it never ran there).
        const servers = [join(home, '.nexus/server'), join(realpathSync(home), '.nexus/server')];
        assert.deepEqual(denied.slice(-1), ['/']);
        for (const p of denied.slice(0, -1)) assert.ok(servers.some((d) => p.startsWith(d + '/')), `${p}: a secret`);
        assert.ok(denied.some((p) => p.endsWith('/.nexus/server/accounts')), 'the accounts denied by name');
    } else {
        assert.ok(denied.includes('/'));
        assert.deepEqual(denied.slice(-1), [realpathSync(home)]);
    }
});

// Git outside the sandbox (Claude's own git status at a session's start, the person's) reads the config of the
// repository a .git file names, and runs what it says. A command must not plant one at the top of the AI's directory,
// and git takes no command from a repository's files: no file-system monitor, no look inside a submodule's working tree.
void test('no tool writes a .git file at the top of the AI\'s directory; git takes no command from the repository', () => {
    const home = mkdtempSync(join(scratch, 'home-'));
    const account = { name: 'a', dir: join(home, '.nexus/server/accounts/a'), configDir: join(home, '.nexus/server/harness/claude/a'),
        token: 'not-a-token' };
    const linked = realpathSync(mkdtempSync(join(scratch, 'linked-')));
    writeFileSync(join(linked, '.git'), 'gitdir: /elsewhere/.git/worktrees/linked\n');
    const checkout = realpathSync(mkdtempSync(join(scratch, 'checkout-')));
    mkdirSync(join(checkout, '.git'));
    for (const limited of [false, true]) {
        const withFile = wallOptions(account, home, linked, () => undefined, 1, { PATH: '/usr/bin:/bin' }, { hook: true }, limited);
        assert.ok(withFile.sandbox.filesystem?.denyWrite?.includes(join(linked, '.git')), `limited ${String(limited)}: a .git file`);
        // A .git directory stays writable: git writes in it at every commit.
        const withDir = wallOptions(account, home, checkout, () => undefined, 1, { PATH: '/usr/bin:/bin' }, { hook: true }, limited);
        assert.ok(!withDir.sandbox.filesystem?.denyWrite?.includes(join(checkout, '.git')), `limited ${String(limited)}: a .git directory`);
    }
    // After the git settings a grant gives, in order.
    const env = hardenedGitEnv({ PATH: '/bin', GIT_CONFIG_COUNT: '1', GIT_CONFIG_KEY_0: 'url.x.insteadOf', GIT_CONFIG_VALUE_0: 'y' });
    assert.deepEqual(env, { PATH: '/bin', GIT_CONFIG_COUNT: '3', GIT_CONFIG_KEY_0: 'url.x.insteadOf', GIT_CONFIG_VALUE_0: 'y',
        GIT_CONFIG_KEY_1: 'core.fsmonitor', GIT_CONFIG_VALUE_1: 'false', GIT_CONFIG_KEY_2: 'diff.ignoreSubmodules', GIT_CONFIG_VALUE_2: 'dirty' });
    assert.equal(hardenedGitEnv({})['GIT_CONFIG_COUNT'], String(kGitHardening.length));
    assert.throws(() => hardenedGitEnv({ GIT_CONFIG_COUNT: '-1' }), /Invalid Git config count/);
    // The push guard the launcher gives every AI's driver (nexus_policy push_guard) stays first, and reaches the AI's git
    // through the credential scrub.
    const guarded = withoutCredentials(hardenedGitEnv({ GIT_CONFIG_COUNT: '1', GIT_CONFIG_KEY_0: 'core.hooksPath',
        GIT_CONFIG_VALUE_0: '/guard/git-hooks' })).env;
    assert.equal(guarded['GIT_CONFIG_KEY_0'], 'core.hooksPath');
    assert.equal(guarded['GIT_CONFIG_VALUE_0'], '/guard/git-hooks');
    assert.equal(guarded['GIT_CONFIG_COUNT'], String(1 + kGitHardening.length));
});

// nova-bus takes a mark under ~/.config/nova-bus (`nexus-server`) as word that its caller is the Nexus server: an AI
// that made or read it could speak as the server on the bus. No walled AI reads, makes or writes anything there, by its
// shell or a file tool: there or not yet, and one working in HOME too.
void test('no walled AI reads, makes or writes anything under ~/.config/nova-bus', async () => {
    const env = { NEXUS_WALL_READ: '', NEXUS_WALL_WRITE: '', PATH: '/usr/bin:/bin' };
    for (const there of [true, false]) {
        const home = realpathSync(mkdtempSync(join(scratch, 'home-')));
        const bus = join(home, '.config/nova-bus');
        if (there) {
            mkdirSync(bus, { recursive: true });
            writeFileSync(join(bus, 'nexus-server'), 'mark\n');
        }
        const account = { name: 'a', dir: join(home, '.nexus/server/accounts/a'), configDir: join(home, '.nexus/server/harness/claude/a'),
            token: 'not-a-token' };
        for (const [cwd, limited] of [[home, false], [mkdtempSync(join(scratch, 'work-')), true]] as const) {
            const o = wallOptions(account, home, cwd, () => undefined, 1, env, { hook: true }, limited);
            const what = `there ${String(there)}, limited ${String(limited)}`;
            assert.ok(o.sandbox.filesystem?.denyWrite?.includes(bus), `${what}: the shell writes none of it`);
            assert.equal(o.sandbox.filesystem?.denyRead?.includes(bus), there, `${what}: the shell reads none of it`);
            const hook = o.hooks.PreToolUse?.[0]?.hooks[0];
            assert.ok(hook !== undefined);
            for (const tool of there ? ['Read', 'Write'] : ['Write']) {
                const out = await hook({ hook_event_name: 'PreToolUse', tool_name: tool, cwd,
                    tool_input: { file_path: join(bus, 'nexus-server'), content: 'x' } } as never, undefined, { signal: new AbortController().signal });
                assert.equal((out as { hookSpecificOutput?: { permissionDecision?: string } }).hookSpecificOutput?.permissionDecision, 'deny',
                    `${what}: ${tool}`);
            }
        }
    }
});

// The hook judges every path a call names, whatever the tool: a list of paths, and paths nested in its arguments, as a
// tool not known today may give them. A search with no path searches the working directory. A call it cannot judge is
// refused, never let through.
void test('the hook judges a list of paths and nested ones, of any tool, and refuses a call it cannot judge', async () => {
    for (const input of [{ paths: [token] }, { file_paths: ['/w/a.c', token] }, { args: { file_path: token } },
        { args: [{ path: token }] }, { commands: [`cat ${token}`] }]) {
        assert.match(refuse('mcp__other__tool', input) ?? '', /accounts' directory/, JSON.stringify(input));
    }
    // A list of words in another field is what a call writes, not where it goes.
    assert.equal(refuse('mcp__other__tool', { lines: [`see ${token}`] }), undefined);
    const d = fakeFs({ '/w/a.c': '1:1', '/h/notes': '1:3' });
    const limit = { roots: ['/w'], reads: [] };
    assert.match(toolRefusal('mcp__other__tool', { file_paths: ['/w/a.c', '/h/notes'] }, wall, '/w', '/h', d, limit) ?? '',
        /limits this AI to its directory/);
    assert.equal(toolRefusal('mcp__other__tool', { file_paths: ['/w/a.c'] }, wall, '/w', '/h', d, limit), undefined);
    // Grep with no path, in a directory the limit does not hold, is a search outside it.
    assert.match(toolRefusal('Grep', { pattern: 'x' }, wall, '/h', '/h', d, limit) ?? '', /limits this AI to its directory/);
    assert.equal(toolRefusal('Grep', { pattern: 'x' }, wall, '/w', '/h', d, limit), undefined);
    const broken: WallFs = { ...d, identity() { throw new Error('no such device'); } };
    const hook = wallHooks(wall, '/w', '/h', broken).PreToolUse?.[0]?.hooks[0];
    assert.ok(hook !== undefined);
    const out = await hook({ session_id: 's', transcript_path: '/t', cwd: '/w', hook_event_name: 'PreToolUse', tool_use_id: 'u',
        tool_name: 'Read', tool_input: { file_path: '/w/a.c' } }, 'u', { signal: new AbortController().signal });
    const decided = (out as { hookSpecificOutput?: { permissionDecision?: string; permissionDecisionReason?: string } }).hookSpecificOutput;
    assert.ok(decided !== undefined);
    assert.equal(decided.permissionDecision, 'deny');
    assert.match(decided.permissionDecisionReason ?? '', /could not check this call \(no such device\)/);
});

// The wall as the server builds it in production: the AIs under the work root, the AI working in one of them. Its own
// directory and each other AI's are writable, the work root itself is not (it holds the session's own settings files),
// and nothing in ~/.ssh is read.
void test('the production layout: an AI under the work root writes its directory and the other AIs\', never the root or ~/.ssh', () => {
    const home = '/Users/me';
    const root = `${home}/NexusWorkspaces`;
    const emma = `${root}/emma`;
    const configDir = `${home}/.nexus/server/harness/claude/a`;
    const env = { NEXUS_WALL_READ: `/usr:${root}:${emma}:${root}/johnny:/tmp`, NEXUS_WALL_WRITE: `${root}:${emma}:${root}/johnny:/tmp` };
    const wide = processWallDirs(env, home, emma, (p) => p, () => true);
    assert.ok(wide !== undefined);
    const limit = limitOf(home, emma, configDir, [], 'darwin', {}, '/usr/local/bin/node', (p) => p, () => true);
    const w = wallOf(home, emma, configDir, (p) => p, [], {}, () => true);
    widenToWall(limit, wide, [...w.secrets, ...w.config]);
    assert.ok(limit.allowWrite.includes(emma) && limit.allowWrite.includes(`${root}/johnny`), 'its directory and the other AI\'s');
    assert.ok(limit.roots.includes(`${root}/johnny`));
    assert.ok(!limit.allowWrite.includes(root) && !limit.roots.includes(root), 'never the work root, which holds its settings files');
    assert.deepEqual(limit.denyRead, ['/'], 'nothing is read but the allow-list');
    assert.ok(!limit.allowRead.includes(home), 'HOME is not read');
    assert.ok(!limit.allowRead.some((p) => p === home || p.startsWith(`${home}/.ssh`)), 'nothing in ~/.ssh is read again');
    assert.ok(wallDenyRules(w, limit).includes(`Read(/${home}/.ssh/**)`), 'nor by the file tools');
});

void test('the shell writes the host\'s nova-reserve ledger by its real path, never a link or a file there', () => {
    const parent = join(scratch, 'var-tmp');
    mkdirSync(parent);
    const real = realpathSync(parent);
    const at = (name: string): string | undefined => novaReserveDir(lstatSync, realpathSync, join(parent, name));
    mkdirSync(join(parent, 'nova-reserve'));
    assert.equal(at('nova-reserve'), `${real}/nova-reserve`, 'the ledger, its parent resolved');
    mkdirSync(join(scratch, 'elsewhere'));
    symlinkSync(join(scratch, 'elsewhere'), join(parent, 'linked'));
    assert.equal(at('linked'), undefined, 'a link is never granted, nor what it points at');
    writeFileSync(join(parent, 'file'), '');
    assert.equal(at('file'), undefined, 'a file is not the ledger');
    assert.equal(at('missing'), undefined, 'no ledger, no grant');
    assert.equal(kNovaReserveDir, '/var/tmp/nova-reserve');
    // macOS: /var/tmp is /private/var/tmp, the spelling the sandbox matches.
    const mac = novaReserveDir(() => ({ isDirectory: () => true, isSymbolicLink: () => false }), realpath);
    assert.equal(mac, '/private/var/tmp/nova-reserve');
});

void test('non-limited walled AI on a shared account cannot read whole account.configDir or peer transcripts', () => {
    const external = realpathSync(mkdtempSync(join(tmpdir(), 'nexus-shared-')));
    try {
        const home = realpathSync(mkdtempSync(join(external, 'home-')));
        const aiA = realpathSync(mkdtempSync(join(external, 'ai-a-')));
        const aiB = realpathSync(mkdtempSync(join(external, 'ai-b-')));
        const configDir = join(home, '.nexus/server/harness/claude/shared');
        const peerProject = projectStateOf(configDir, aiB);
        mkdirSync(peerProject, { recursive: true });
        writeFileSync(join(peerProject, 'session.jsonl'), '{"secret":"peer"}\n');
        const account = { name: 'shared', dir: join(home, '.nexus/server/accounts/shared'), configDir, token: 'not-a-token' };
        const tmpA = realpathSync(mkdtempSync(join(external, 'tmp-a-')));
        const env = { NEXUS_WALL_READ: '', NEXUS_WALL_WRITE: '', PATH: '/usr/bin:/bin', TMPDIR: tmpA };
        const o = wallOptions(account, home, aiA, () => undefined, 1, env, { hook: true }, false) as ReturnType<typeof wallOptions> & { additionalDirectories?: string[] };
        const allowRead = o.sandbox.filesystem?.allowRead ?? [];
        assert.ok(!allowRead.includes(configDir), 'whole account.configDir must not be in allowRead');
        assert.ok(allowRead.includes(projectStateOf(configDir, aiA)), 'own project state stays readable');
        assert.ok(allowRead.includes(`${configDir}/shell-snapshots`), 'shell-snapshots stays readable');
        assert.ok(allowRead.includes(`${configDir}/session-env`), 'session-env stays readable');
        const addDirs = o.additionalDirectories ?? [];
        assert.ok(!addDirs.includes(configDir), 'whole account.configDir must not be in additionalDirectories');
        const peerTranscript = join(peerProject, 'session.jsonl');
        assert.ok(!allowRead.some((p) => peerTranscript === p || peerTranscript.startsWith(`${p}/`)), 'peer transcript must not be under allowRead');
    } finally {
        rmSync(external, { recursive: true, force: true });
    }
});

void test('wallOptions refuses memoryDir inside protected non-.nexus wall.config paths like ~/.ssh/sub', () => {
    const home = realpathSync(mkdtempSync(join(scratch, 'mem-home-')));
    const cwd = realpathSync(mkdtempSync(join(scratch, 'mem-cwd-')));
    const sshSub = join(home, '.ssh/sub');
    mkdirSync(sshSub, { recursive: true });
    const configDir = join(home, '.nexus/server/harness/claude/a');
    mkdirSync(configDir, { recursive: true });
    const account = { name: 'a', dir: join(home, '.nexus/server/accounts/a'), configDir, token: 'not-a-token' };
    assert.throws(
        () => wallOptions(account, home, cwd, () => undefined, 1, { PATH: '/usr/bin:/bin' }, { hook: true }, true, [], [], [], sshSub),
        /memory directory/,
    );
});

void test('wallOptions refuses resolved writeDirs containing control characters such as newline', () => {
    const external = realpathSync(mkdtempSync(join(tmpdir(), 'nexus-ctrl-')));
    try {
        const home = realpathSync(mkdtempSync(join(external, 'home-')));
        const cwd = realpathSync(mkdtempSync(join(external, 'cwd-')));
        const badTarget = join(external, 'ctrl-bad\ndir');
        mkdirSync(badTarget, { recursive: true });
        const linkDir = join(external, 'ctrl-link');
        symlinkSync(badTarget, linkDir);
        const configDir = join(home, '.nexus/server/harness/claude/a');
        mkdirSync(configDir, { recursive: true });
        const account = { name: 'a', dir: join(home, '.nexus/server/accounts/a'), configDir, token: 'not-a-token' };
        assert.throws(
            () => wallOptions(account, home, cwd, () => undefined, 1, { PATH: '/usr/bin:/bin' }, { hook: true }, true, [], [linkDir]),
            /overlaps a protected path or is not a directory/,
        );
    } finally {
        rmSync(external, { recursive: true, force: true });
    }
});
