// The driver's --check (docs/driver-protocol.md, "Checking that a driver can start"): everything a start does that
// reaches no model, no network service and nothing shared, then one line, `ready` or the `error` naming the step that
// failed. It binds no port, starts no query, writes no file and reads no standard input. Everything outside the
// process comes in through a CheckSystem, so the unit tests run it on a made-up machine.

import { accessSync, constants, existsSync, fstatSync, openSync, closeSync, readdirSync, readFileSync } from 'node:fs';

import { isAccount, readAccount, type Account, type AccountRefusal } from './account.js';
import { claudeArgumentRefusal, claudeToRun, claudeVersionRefusal, findClaudeHere, kClaudeDeadlineMs, runForCheck, runVersion, type VersionRun } from './claude.js';
import { kFeatures, parseArguments, type Arguments } from './driver.js';
import { openMemoryDir, type MemoryFs } from './memory.js';
import { encode, kProtocolVersion, type CheckFields, type CheckStep, type DriverMessage } from './protocol.js';
import { realRootFs, type RootFs } from './grant-root.js';
import { limitedStartRefusal, ownDirectory, readStartupContext, rootFsOf } from './run.js';
import { listedTools, toolProblems, type Listed } from './tool-check.js';

export type { VersionRun } from './claude.js';

/** How long the Claude --claude names may take to answer --version before it counts as hung. */
export const kCheckDeadlineMs = kClaudeDeadlineMs;

/** The file of a verified account's grant, in its directory (src/server/nexus-claude-auth STORE). */
export const kVerifiedGrantFile = 'verified-claude.json';

/** The credential helper's read of the OAuth settings its renewal takes from the Claude CLI, and nothing else: no
 * account, no credential, no network (src/server/nexus-claude-auth `settings`). Exit 0, or 17 when it cannot read them. */
export function oauthSettingsArgs(claude: string): string[] {
    return ['settings', '--claude', claude];
}

/** The helper's exit when the CLI's OAuth settings cannot be read (nexus-claude-auth Refusal(17)). */
export const kSettingsUnread = 17;

/** The machine a check looks at. Each method throws the operating system's error (with its `code`) when it fails. */
export interface CheckSystem {
    platform: string;
    arch: string;
    home: string;                       // HOME, for a limited AI's checks
    realpath(path: string): string;
    // What stands at a path itself and who nexus runs as (grant-root.ts RootFs); a made-up machine names none, and
    // every path that resolves is then a directory of the person's.
    lstat?: RootFs['lstat'];
    uid?: number;
    listDir(path: string): void;
    exists(path: string): boolean;
    executable(path: string): void;     // a file this process may run
    readGrant(path: string): { mode: number; text: string };    // a file, read without following a link
    runVersion(path: string, deadlineMs: number): Promise<VersionRun>;
    // The credential helper run with `args` (oauthSettingsArgs), under the deadline.
    runHelper: (helper: string, args: readonly string[], deadlineMs: number) => Promise<VersionRun>;
    // The person's claude when --claude names none (claude.ts findClaude); absent, none is found.
    findClaude?: () => string | undefined;
    // Every tool the driver's MCP server lists with every binding on (tool-check.ts listedTools), listed in-process.
    tools: () => Promise<Listed>;
}

const kReasons: Readonly<Record<string, string>> = {
    EPERM: 'Operation not permitted',
    EACCES: 'Permission denied',
    ENOENT: 'No such file or directory',
    ENOTDIR: 'Not a directory',
    ELOOP: 'Too many levels of symbolic links',
    EIO: 'Input/output error',
};

/** The error's code (EPERM, ENOENT...), or EIO when it has none. */
function codeOf(e: unknown): string {
    const code = (e as { code?: unknown }).code;
    return typeof code === 'string' && code !== '' ? code : 'EIO';
}

function reason(code: string): string {
    return kReasons[code] ?? code;
}

class Failed extends Error {
    constructor(readonly step: CheckStep, cause: string, readonly fix: string, readonly fields: CheckFields = {},
        readonly code: 'other' | 'no-credential' = 'other') {
        super(cause);
    }
}

function checkCwd(cwd: string, sys: CheckSystem): void {
    try {
        sys.listDir(cwd);
    } catch (e) {
        const code = codeOf(e);
        const fields = { path: cwd, errno: code };
        if (sys.platform === 'darwin' && code === 'EPERM') {
            throw new Failed('cwd', `macOS privacy refused listing the working directory ${cwd} (${reason(code)})`,
                'allow nexus-server to read this folder in macOS privacy settings', fields);
        }
        if (code === 'ENOENT') {
            throw new Failed('cwd', `the working directory ${cwd} does not exist`,
                'make the directory, or correct the instance\'s dir in ais.json', fields);
        }
        throw new Failed('cwd', `the working directory ${cwd} cannot be listed (${reason(code)})`,
            'let the user nexus-server runs as list the directory, or correct the instance\'s dir in ais.json', fields);
    }
}

/**
 * The AI's memory directory (--memory-dir) as a start would open it (memory.ts openMemoryDir), making nothing: one
 * ais.json names must be there; nexus's own place for it may be missing, and the start makes it.
 */
function checkMemory(args: Arguments, sys: CheckSystem): void {
    if (args.memoryDir === undefined) {
        return;
    }
    const fs: MemoryFs = {
        realpath: (p) => sys.realpath(p),
        isDirectory(p) {
            if (!sys.exists(p)) return undefined;
            try {
                sys.listDir(p);
                return true;
            } catch (e) {
                if (codeOf(e) === 'ENOTDIR') return false;
                throw e;
            }
        },
        mkdir: () => { throw new Error('a check makes nothing'); },
        ownedByOther: () => false,
        roots: rootFsOf(sys),
    };
    const memory = openMemoryDir(args.memoryDir, sys.home, false, fs, args.noSandbox !== true);
    if (!('dir' in memory)) {
        throw new Failed('definition', memory.cause, memory.fix, { path: args.memoryDir });
    }
}

function checkLimit(args: Arguments, sys: CheckSystem, tools: { cause: string; fix: string } | undefined): void {
    const fix = 'give this instance a directory of its own in ais.json, or, for an AI on no API-billed account, '
        + 'set its "limit" to false there (docs/accounts.md, "limit")';
    // Inside the wall (every AI but the admin), its directory is the directory itself, as a start requires (run.ts
    // ownDirectory): a link at its name or in its path is refused, never resolved and granted.
    if (args.noSandbox !== true) {
        const own = ownDirectory(args.cwd, sys);
        if (!('real' in own)) {
            throw new Failed(args.limit !== undefined ? 'limit' : 'cwd', own.cause, own.fix, { path: args.cwd });
        }
        if (args.limit !== undefined) {
            const why = limitedStartRefusal({ ...args, cwd: own.real }, sys);
            if (why !== undefined) {
                throw new Failed('limit', why, fix);
            }
        }
    }
    if (tools !== undefined && !args.noSandbox) {
        // An unlimited AI runs in the sandbox too: without it the start is refused all the same.
        throw new Failed(args.limit !== undefined ? 'limit' : 'harness', `no sandbox for the AI: ${tools.cause}`, tools.fix);
    }
}

function checkAccount(args: Arguments, sys: CheckSystem, findAccount: (name: string, verified: boolean) => Account | AccountRefusal): void {
    const found = findAccount(args.account, args.verified !== undefined);
    if (!isAccount(found)) {
        throw new Failed('account', found.cause, found.fix, { account: args.account }, 'no-credential');
    }
    const verified = args.verified;
    if (verified === undefined) {
        return;
    }
    // The broker refreshes and checks the grant at the first prompt; here only that it is there, for this email.
    try {
        sys.executable(verified.helper);
    } catch (e) {
        throw new Failed('account', `the credential broker ${verified.helper} cannot be run (${reason(codeOf(e))})`,
            'start the driver from nexus-server, which names its own broker', { path: verified.helper, errno: codeOf(e) });
    }
    const path = `${found.dir}/${kVerifiedGrantFile}`;
    const signIn = `sign in to ${args.account} in nexus with its configured email`;
    let grant;
    try {
        grant = sys.readGrant(path);
    } catch (e) {
        const code = codeOf(e);
        if (code === 'ENOENT') {
            throw new Failed('account', `the account ${args.account} has no verified sign-in: ${path} is missing`, signIn,
                { account: args.account }, 'no-credential');
        }
        throw new Failed('account', `the account ${args.account}'s sign-in ${path} cannot be read (${reason(code)})`,
            `make it a file of the user nexus-server runs as, mode 0600, or ${signIn}`, { path, errno: code });
    }
    if ((grant.mode & 0o077) !== 0) {
        throw new Failed('account', `the account ${args.account}'s sign-in ${path} has mode 0${(grant.mode & 0o777).toString(8)}, `
            + 'so others can read it', `run \`chmod 600 ${path}\``, { path });
    }
    let email: unknown;
    try {
        email = (JSON.parse(grant.text) as { email?: unknown }).email;
    } catch {
        email = undefined;
    }
    if (typeof email !== 'string' || email.toLowerCase() !== verified.email.toLowerCase()) {
        throw new Failed('account', `the account ${args.account}'s sign-in is not for its configured email`, signIn,
            { account: args.account }, 'no-credential');
    }
}

/**
 * The Claude this AI runs: the one --claude names, else the one claudeToRun finds (a drivers file from before setup
 * named it), which must answer --version, within the deadline, with a version
 * no older than the one nexus measured its walls on (claude.ts). Never one of the driver's own: it installs none.
 */
async function checkClaude(args: Arguments, sys: CheckSystem): Promise<void> {
    const found = claudeToRun(args.claudePath, args.verified?.claude, () => sys.findClaude?.());
    const named = claudeArgumentRefusal(found, args.verified?.claude);
    if (named !== undefined) {
        throw new Failed('harness', named.cause, named.fix, named.fields);
    }
    const path = found ?? '';
    const refused = claudeVersionRefusal(path, await sys.runVersion(path, kCheckDeadlineMs));
    if (refused !== undefined) {
        throw new Failed('harness', refused.cause, refused.fix, refused.fields);
    }
}

/**
 * A verified account's login is renewed by the server through the credential helper, with the OAuth settings it reads
 * from this Claude's own file: a Claude whose settings it cannot read is one whose login runs out within hours (Claude
 * Code 2.1.339, 2026-12-07: the driver crash-looped for 7.5 hours once the token ended). So the check reads them, as
 * the renewal does, asking no provider and reading no credential; a harness update to such a Claude is sent back
 * (docs/harness-updates.md, "The AIs checked before and after").
 */
async function checkRenewal(args: Arguments, sys: CheckSystem): Promise<void> {
    const verified = args.verified;
    if (verified === undefined) {
        return;
    }
    const { helper, claude } = verified;
    const run = await sys.runHelper(helper, oauthSettingsArgs(claude), kCheckDeadlineMs);
    const fix = `install a Claude Code whose login nexus can renew (\`nexus-server harnesses\` says which version ran `
        + 'before; a harness update goes back to it by itself), or update nexus';
    if (run !== 'timeout' && 'status' in run && run.status === 0) {
        return;
    }
    if (run !== 'timeout' && 'status' in run && run.status === kSettingsUnread) {
        throw new Failed('harness', `the Claude executable ${claude}'s OAuth settings could not be read, so nexus could not `
            + `renew ${args.account}'s login on it`, fix, { path: claude, status: run.status });
    }
    const how = run === 'timeout' ? `did not finish within ${kCheckDeadlineMs / 1000} seconds`
        : 'error' in run ? `could not be started (${reason(run.error)})`
        : 'signal' in run ? `was ended by signal ${run.signal}` : `exited with status ${run.status}`;
    const fields: CheckFields = run === 'timeout' ? { path: helper, errno: 'ETIMEDOUT' }
        : 'error' in run ? { path: helper, errno: run.error }
        : 'signal' in run ? { path: helper, signal: run.signal } : { path: helper, status: run.status };
    throw new Failed('harness', `the credential broker ${helper} ${how} reading the OAuth settings of ${claude}, so nexus `
        + `could not renew ${args.account}'s login on it`, fix, fields);
}

/** Every tool the driver lists has a schema every harness takes: one a harness refuses ends every session before
 * its first turn (2026-12-01). */
async function checkTools(sys: CheckSystem): Promise<void> {
    const found = toolProblems(await sys.tools());
    if (found.length > 0) {
        throw new Failed('tools', 'this driver lists a tool its harness refuses, so no session can start: ' +
            found.join('; '), 'install a build whose drivers pass this check (nexus-server install rolls back to the ' +
            'build before when its drivers fail it), or fix the tool\'s schema');
    }
}

/**
 * The check: the hello, then `ready` or one `error` (code `no-credential` for a missing login, else `other`) carrying
 * the step that failed and its CheckFields. `tools` is why the AI's sandbox cannot be set up here, if it cannot.
 */
export async function checkStart(argv: readonly string[], sys: CheckSystem,
    findAccount: (name: string, verified: boolean) => Account | AccountRefusal, tools?: { cause: string; fix: string }):
    Promise<DriverMessage[]> {
    const hello: DriverMessage = { kind: 'hello', protocol: kProtocolVersion, harness: 'claude', features: [...kFeatures] };
    try {
        const args = parseArguments(argv);
        if ('error' in args) {
            throw new Failed('arguments', args.error, 'fix this AI\'s line in nexus-server\'s drivers file');
        }
        const context = readStartupContext(args);
        if (context !== undefined) {
            throw new Failed('definition', context.cause, context.fix);
        }
        checkCwd(args.cwd, sys);
        checkMemory(args, sys);
        checkLimit(args, sys, tools);
        checkAccount(args, sys, findAccount);
        await checkClaude(args, sys);
        await checkRenewal(args, sys);
        await checkTools(sys);
        return [hello, { kind: 'ready' }];
    } catch (e) {
        if (!(e instanceof Failed)) {
            throw e;
        }
        return [hello, { kind: 'error', code: e.code, cause: e.message, fix: e.fix, check: e.step, ...e.fields }];
    }
}

/** This machine. */
export function realCheckSystem(home: string): CheckSystem {
    return {
        platform: process.platform,
        arch: process.arch,
        home,
        realpath: realRootFs.realpath,
        lstat: realRootFs.lstat,
        ...(realRootFs.uid === undefined ? {} : { uid: realRootFs.uid }),
        listDir: (path) => { readdirSync(path); },
        exists: (path) => existsSync(path),
        executable: (path) => { accessSync(path, constants.X_OK); },
        readGrant: (path) => {
            const fd = openSync(path, constants.O_RDONLY | constants.O_NOFOLLOW);
            try {
                return { mode: fstatSync(fd).mode, text: readFileSync(fd, 'utf8') };
            } finally {
                closeSync(fd);
            }
        },
        runVersion,
        runHelper: runForCheck,
        findClaude: findClaudeHere,
        tools: listedTools,
    };
}

/**
 * Runs the check for this process (main.ts): the account read as a start reads it (account.ts, under HOME), the
 * lines written, then the exit: 0 after `ready`, 1 after an error. `tools` is why the AI's sandbox cannot be set up.
 */
export function runCheck(tools?: { cause: string; fix: string }): void {
    const home = process.env['HOME'] ?? '';
    void checkStart(process.argv.slice(2), realCheckSystem(home), (name, verified) => readAccount(home, name, verified), tools)
        .then((lines) => {
            for (const line of lines) {
                process.stdout.write(encode(line));
            }
            const code = lines.at(-1)?.kind === 'ready' ? 0 : 1;
            // Standard output to a pipe is asynchronous on macOS: exit once what was written has gone.
            process.stdout.write('', () => process.exit(code));
        });
}
