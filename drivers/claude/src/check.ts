// The driver's --check (docs/driver-protocol.md, "Checking that a driver can start"): everything a start does that
// reaches no model, no network service and nothing shared, then one line, `ready` or the `error` naming the step that
// failed. It binds no port, starts no query, writes no file and reads no standard input. Everything outside the
// process comes in through a CheckSystem, so the unit tests run it on a made-up machine.

import { spawn } from 'node:child_process';
import { accessSync, constants, existsSync, fstatSync, openSync, closeSync, readdirSync, readFileSync, realpathSync } from 'node:fs';
import { createRequire } from 'node:module';
import { constants as osConstants } from 'node:os';
import { dirname } from 'node:path';

import { isAccount, readAccount, type Account, type AccountRefusal } from './account.js';
import { kFeatures, parseArguments, type Arguments } from './driver.js';
import { openMemoryDir, type MemoryFs } from './memory.js';
import { encode, kProtocolVersion, type CheckFields, type CheckStep, type DriverMessage } from './protocol.js';
import { limitedStartRefusal, readStartupContext, resolvedCwd } from './run.js';
import { listedTools, toolProblems, type Listed } from './tool-check.js';

/** How long a Claude named by --claude may take to answer --version before it counts as hung. */
export const kCheckDeadlineMs = 10_000;

/** The file of a verified account's grant, in its directory (src/server/nexus-claude-auth STORE). */
export const kVerifiedGrantFile = 'verified-claude.json';

/** How `<claude> --version` ended: it could not start (the errno's name), a signal, an exit status, or the deadline. */
export type VersionRun = { error: string } | { signal: number } | { status: number } | 'timeout';

/** The machine a check looks at. Each method throws the operating system's error (with its `code`) when it fails. */
export interface CheckSystem {
    platform: string;
    arch: string;
    musl: boolean;                      // a Linux whose C library is musl: the SDK prefers its musl Claude there
    home: string;                       // HOME, for a limited AI's checks
    nodeModules: string;                // the node_modules the SDK's package is in, where it looks for its Claude
    realpath(path: string): string;
    listDir(path: string): void;
    exists(path: string): boolean;
    executable(path: string): void;     // a file this process may run
    readGrant(path: string): { mode: number; text: string };    // a file, read without following a link
    runVersion(path: string, deadlineMs: number): Promise<VersionRun>;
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

/**
 * The paths the SDK tries, in order, for the Claude it ships when no --claude is given: its per-platform package's
 * `claude` (the SDK's own resolution, sdk.mjs: the musl build first on a musl Linux, then the other).
 */
export function bundledClaude(sys: Pick<CheckSystem, 'platform' | 'arch' | 'musl' | 'nodeModules'>): string[] {
    const sdk = '@anthropic-ai/claude-agent-sdk';
    const glibc = `${sdk}-linux-${sys.arch}`;
    const musl = `${glibc}-musl`;
    const packages = sys.platform === 'linux' ? (sys.musl ? [musl, glibc] : [glibc, musl])
        : [`${sdk}-${sys.platform}-${sys.arch}`];
    const exe = sys.platform === 'win32' ? '.exe' : '';
    return packages.map((p) => `${sys.nodeModules}/${p}/claude${exe}`);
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
    };
    const memory = openMemoryDir(args.memoryDir, sys.home, false, fs);
    if (!('dir' in memory)) {
        throw new Failed('definition', memory.cause, memory.fix, { path: args.memoryDir });
    }
}

function checkLimit(args: Arguments, sys: CheckSystem, tools: { cause: string; fix: string } | undefined): void {
    const fix = 'give this instance a directory of its own in ais.json, or, for an AI on no API-billed account, '
        + 'set its "limit" to false there (docs/accounts.md, "limit")';
    if (args.limit !== undefined) {
        const resolved = resolvedCwd(args.cwd, sys);
        if (resolved === undefined) {
            throw new Failed('limit', `this AI is limited to its directory, and ${args.cwd} does not resolve`, fix,
                { path: args.cwd });
        }
        const why = limitedStartRefusal({ ...args, cwd: resolved }, sys);
        if (why !== undefined) {
            throw new Failed('limit', why, fix);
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

async function checkClaude(args: Arguments, sys: CheckSystem): Promise<void> {
    if (args.claudePath !== undefined) {
        const path = args.claudePath;
        const fix = `install a working claude at ${path}, or correct --claude in this AI's line in nexus-server's drivers file`;
        const run = await sys.runVersion(path, kCheckDeadlineMs);
        if (run === 'timeout') {
            throw new Failed('harness', `the Claude executable ${path} did not answer --version within ${kCheckDeadlineMs / 1000} seconds`,
                fix, { path, errno: 'ETIMEDOUT' });
        }
        if ('error' in run) {
            throw new Failed('harness', `the Claude executable ${path} could not be started (${reason(run.error)})`, fix,
                { path, errno: run.error });
        }
        if ('signal' in run) {
            throw new Failed('harness', `the Claude executable ${path} was ended by signal ${run.signal} when asked for its version`,
                fix, { path, signal: run.signal });
        }
        if (run.status !== 0) {
            throw new Failed('harness', `the Claude executable ${path} exited with status ${run.status} when asked for its version`,
                fix, { path, status: run.status });
        }
        return;
    }
    const candidates = bundledClaude(sys);
    const fix = 'install the driver\'s packages again with npm ci, without --omit=optional (drivers/claude), or name a claude '
        + 'with --claude in this AI\'s line in nexus-server\'s drivers file';
    const path = candidates.find((p) => sys.exists(p));
    if (path === undefined) {
        throw new Failed('harness', `the Claude executable the SDK ships for ${sys.platform}-${sys.arch} is not installed`, fix,
            { path: candidates[0] ?? sys.nodeModules, errno: 'ENOENT' });
    }
    try {
        sys.executable(path);
    } catch (e) {
        throw new Failed('harness', `the Claude executable the SDK ships, ${path}, cannot be run (${reason(codeOf(e))})`, fix,
            { path, errno: codeOf(e) });
    }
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
        await checkTools(sys);
        return [hello, { kind: 'ready' }];
    } catch (e) {
        if (!(e instanceof Failed)) {
            throw e;
        }
        return [hello, { kind: 'error', code: e.code, cause: e.message, fix: e.fix, check: e.step, ...e.fields }];
    }
}

/** Runs `<path> --version` with its standard input closed and its output dropped, ended at the deadline. */
function runVersion(path: string, deadlineMs: number): Promise<VersionRun> {
    return new Promise((resolve) => {
        const child = spawn(path, ['--version'], { stdio: 'ignore', detached: true });
        const timer = setTimeout(() => {
            resolve('timeout');
            try {
                if (child.pid !== undefined) process.kill(-child.pid, 'SIGKILL');
            } catch {
                child.kill('SIGKILL');
            }
        }, deadlineMs);
        child.once('error', (e) => { clearTimeout(timer); resolve({ error: codeOf(e) }); });
        child.once('exit', (status, signal) => {
            clearTimeout(timer);
            if (signal !== null) {
                resolve({ signal: osConstants.signals[signal] });
            } else {
                resolve({ status: status ?? 0 });
            }
        });
    });
}

/** This machine. */
export function realCheckSystem(home: string): CheckSystem {
    const report = process.report.getReport() as { header?: { glibcVersionRuntime?: string } };
    return {
        platform: process.platform,
        arch: process.arch,
        musl: process.platform === 'linux' && report.header?.glibcVersionRuntime === undefined,
        home,
        // node_modules/@anthropic-ai/claude-agent-sdk/sdk.mjs: three directories up.
        nodeModules: dirname(dirname(dirname(createRequire(import.meta.url).resolve('@anthropic-ai/claude-agent-sdk')))),
        realpath: (path) => realpathSync(path),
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
