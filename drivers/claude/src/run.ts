// The driver as a process: its arguments, standard input and output, and its exit, around a way to start the harness.
// main.ts gives it the Claude Agent SDK; the conformance test's fake-main.ts a scripted query.

import { closeSync, fstatSync, openSync, readdirSync, readSync, realpathSync, statSync } from 'node:fs';

import { isAccount, openConfigDir, readAccount, type Account, type AccountRefusal } from './account.js';
import { claudeArgumentRefusal, claudeToRun, claudeVersionRefusal, findClaudeHere, runVersionSync, type VersionRun } from './claude.js';
import { Driver, newSessionId, parseArguments, type Arguments, type Harness, type HarnessStart, type Host } from './driver.js';
import { openMemoryDir } from './memory.js';
import { encode, kProtocolVersion, type DriverMessage } from './protocol.js';
import { SessionTitle, type TitleFiles } from './session-title.js';
import { verifiedAccess, verifiedAccessWaiting } from './verified.js';
import { kDataRoots, limitRefusal } from './wall.js';

/** Where the driver runs, for a limited AI's checks: HOME, the platform, and how a path resolves. */
export interface Place {
    home: string;
    platform: string;
    realpath: (p: string) => string;
}

// realpath(3) itself (realpathSync.native): on macOS each component in its case on disk.
const kHere: Place = { home: process.env['HOME'] ?? '', platform: process.platform, realpath: (p) => realpathSync.native(p) };

/**
 * Why a limited AI (--limit cwd) cannot start here, or undefined: the limit is enforced or the session does not
 * start (fail closed). Only on the platforms whose sandbox nexus has measured it on (kDataRoots), and never in a
 * directory that would hold what the limit keeps out (limitRefusal). The Claude it holds on is checked for every start,
 * limited or not (claude.ts: no older than the version nexus measured it on).
 */
export function limitedStartRefusal(args: Arguments, place: Place): string | undefined {
    if (args.limit === undefined) {
        return undefined;
    }
    if (kDataRoots[place.platform] === undefined) {
        return `this AI is limited to its directory, and nexus cannot limit it on ${place.platform}`;
    }
    if (place.home === '') {
        return 'this AI is limited to its directory, and HOME is not set, so the driver cannot tell what to keep it from';
    }
    const why = limitRefusal(args.cwd, place.home, place.realpath);
    return why === undefined ? undefined : `this AI is limited to its directory, and ${why}`;
}

/**
 * The working directory a limited AI works in: resolved once, here, and that one path is the one checked
 * (limitRefusal), given to the sandbox and the file tools (limitOf) and given to Claude. Undefined when it does not
 * resolve (a limited session then does not start).
 */
export function resolvedCwd(cwd: string, place: Place): string | undefined {
    try {
        return place.realpath(cwd);
    } catch {
        return undefined;
    }
}

function isDirectory(path: string): boolean {
    try {
        return statSync(path).isDirectory();
    } catch {
        return false;
    }
}

/**
 * Reads the AI's standing instructions from --startup-context-fd (or --primary-context-fd) into `args`, and closes the
 * descriptor: undefined, or the error that refuses the start.
 */
export function readStartupContext(args: Arguments): Extract<DriverMessage, { kind: 'error' }> | undefined {
    if (args.startupContextFd === undefined) {
        return undefined;
    }
    const fd = args.startupContextFd;
    try {
        try {
            const file = fstatSync(fd);
            if (!file.isFile() || file.size < 1 || file.size > 256 * 1024) throw new Error();
            const bytes = Buffer.alloc(file.size + 1);
            let length = 0;
            while (length < bytes.length) {
                const n = readSync(fd, bytes, length, bytes.length - length, null);
                if (n === 0) break;
                length += n;
            }
            if (length > file.size) throw new Error();
            args.startupContext = new TextDecoder('utf-8', { fatal: true }).decode(bytes.subarray(0, length));
            if (!args.startupContext.trim()) throw new Error();
        } finally {
            closeSync(fd);
        }
    } catch {
        return { kind: 'error', code: 'other',
            cause: args.primarySession ? 'Could not read the initial session context' : 'Could not read the AI startup context',
            fix: args.primarySession ? 'Check the initial session launcher on the nexus server.'
                : 'Check the AI definition and its configured home files on the nexus server.' };
    }
    return undefined;
}

/**
 * What the driver starts with: its arguments and its account, or the lines that refuse the start (hello, then an
 * error: `other` for arguments or a directory that cannot be used, or no sandbox for the AI on this machine (`tools`,
 * tools.ts), `no-credential` for an account with no login). No
 * line ever holds the account's token. The Claude it runs is the one --claude names, else the one claudeToRun finds
 * with `findClaude`, asked its version with `claudeVersion` (claude.ts): none, one that does not run, or one older
 * than nexus measured, refuses the start.
 */
export function prepare(argv: readonly string[], isDir: (path: string) => boolean,
    findAccount: (name: string, verified: boolean) => Account | AccountRefusal,
    openConfig: (account: Account, migrateSettings: boolean) => string | undefined = () => undefined,
    tools?: { cause: string; fix: string }, place: Place = kHere,
    claudeVersion: (path: string) => VersionRun = runVersionSync, findClaude: () => string | undefined = findClaudeHere):
    { args: Arguments; account: Account } | { refusal: DriverMessage[] } {
    const hello: DriverMessage = { kind: 'hello', protocol: kProtocolVersion, harness: 'claude', features: ['limit', 'check'] };
    const args = parseArguments(argv);
    if ('error' in args) {
        return { refusal: [hello, { kind: 'error', cause: args.error, fix: 'fix the driver\'s line in nexus-server\'s drivers file', code: 'other' }] };
    }
    const context = readStartupContext(args);
    if (context !== undefined) {
        return { refusal: [hello, context] };
    }
    // A drivers file from before setup named --claude: the server's configured claude, else the person's on the PATH.
    const named = claudeToRun(args.claudePath, args.verified?.claude, findClaude);
    if (named !== undefined) args.claudePath = named;
    const claude = claudeArgumentRefusal(args.claudePath, args.verified?.claude)
        ?? claudeVersionRefusal(args.claudePath ?? '', claudeVersion(args.claudePath ?? ''));
    if (claude !== undefined) {
        return { refusal: [hello, { kind: 'error', cause: claude.cause, fix: claude.fix, code: 'other' }] };
    }
    if (!isDir(args.cwd)) {
        return { refusal: [hello, { kind: 'error', cause: `cannot work in ${args.cwd}: it is not a directory`,
            fix: 'give the AI a working directory that exists, in nexus-server\'s drivers file', code: 'other' }] };
    }
    if (args.limit !== undefined) {
        const resolved = resolvedCwd(args.cwd, place);
        if (resolved === undefined) {
            return { refusal: [hello, { kind: 'error', cause: `this AI is limited to its directory, and ${args.cwd} `
                + 'does not resolve', fix: 'give this instance a working directory that exists, in ais.json (docs/accounts.md, "limit")', code: 'other' }] };
        }
        // Its own real path, never what a link in it names: the server and the launcher named it, and a link put in
        // its place (by whoever writes its parent) would make the wall grant the link's target.
        if (resolved !== (args.cwd.replace(/\/+$/, '') || '/')) {
            return { refusal: [hello, { kind: 'error', cause: `this AI is limited to its directory, and ${args.cwd} is `
                + `not its own real path (it is ${resolved}): a link in it would be what the wall grants`,
                fix: 'name the directory itself, by its real path, as the instance\'s "dir" in ais.json (docs/accounts.md, "limit")',
                code: 'other' }] };
        }
        args.cwd = resolved;
    }
    const unlimitable = limitedStartRefusal(args, place);
    if (unlimitable !== undefined) {
        return { refusal: [hello, { kind: 'error', cause: unlimitable,
            fix: 'give this instance a directory of its own in ais.json, or, for an AI on no API-billed account, '
                + 'set its "limit" to false there (docs/accounts.md, "limit")', code: 'other' }] };
    }
    if (tools !== undefined) {
        return { refusal: [hello, { kind: 'error', cause: `no sandbox for the AI: ${tools.cause}`, fix: tools.fix,
            code: 'other' }] };
    }
    // The AI's own memory, the same on every account: made when it is nexus's own place for it (memory.ts).
    if (args.memoryDir !== undefined) {
        const memory = openMemoryDir(args.memoryDir, place.home);
        if (!('dir' in memory)) {
            return { refusal: [hello, { kind: 'error', cause: memory.cause, fix: memory.fix, code: 'other' }] };
        }
        args.memoryDir = memory.dir;
    }
    const found = findAccount(args.account, args.verified !== undefined);
    if (!isAccount(found)) {
        return { refusal: [hello, { kind: 'error', cause: found.cause, fix: found.fix, code: 'no-credential' }] };
    }
    // Only legacy accounts migrate old settings from their secret directory. A verified token cannot
    // be used to detect a legacy credential accidentally embedded in those files.
    const config = openConfig(found, args.verified === undefined);
    if (config !== undefined) {
        return { refusal: [hello, { kind: 'error', cause: `the account ${found.name}'s Claude state: ${config}`,
            fix: 'fix the directory named, then start the session again', code: 'other' }] };
    }
    return { args, account: found };
}

/**
 * Runs the driver over this process's standard input and output until its input ends or it refuses to go on. Before
 * anything else it refuses to start when the AI's sandbox cannot run here (`tools`), finds the --account's login with
 * `findAccount` (account.ts, under HOME), and refuses to start without one, then makes the account's Claude state
 * directory with `openConfig`; every harness then starts on that account.
 */
export function runProcess(startHarness: (start: HarnessStart, account: Account) => Harness, removed: readonly string[],
    findAccount: (name: string, verified: boolean) => Account | AccountRefusal = (name, verified) => readAccount(process.env['HOME'], name, verified),
    openConfig: (account: Account, migrateSettings: boolean) => string | undefined = openConfigDir,
    tools?: { cause: string; fix: string }, claudeVersion: (path: string) => VersionRun = runVersionSync): void {
    let exiting = false;
    const ready = prepare(process.argv.slice(2), isDirectory, findAccount, openConfig, tools, kHere, claudeVersion);
    const account = 'refusal' in ready ? undefined : ready.account;
    const verified = 'refusal' in ready ? undefined : ready.args.verified;
    let launchedToken: string | undefined;
    const host: Host = {
        ...(verified && account ? {
            async refreshCredential() {
                const access = await verifiedAccessWaiting(() => verifiedAccess(verified, account.dir));
                if (typeof access === 'string') return access;
                account.token = access.token;
                return access.token === launchedToken ? 'same' as const : 'changed' as const;
            },
        } : {}),
        write(line) {
            process.stdout.write(line);
        },
        log(text) {
            process.stderr.write(text + '\n');
        },
        exit(code) {
            if (exiting) {
                return;
            }
            exiting = true;
            // Standard output to a pipe is asynchronous on macOS: exit once what was written has gone.
            process.stdout.write('', () => process.exit(code));
            process.stdout.once('error', () => process.exit(code));
        },
        startHarness(start) {
            if (account === undefined) {
                throw new Error('the harness started before the account was read');
            }
            launchedToken = account.token;
            return startHarness(start, { ...account });
        },
        newSessionId,
    };
    if (removed.length > 0) {
        host.log(`nexus-claude-driver: removed from Claude's environment: ${removed.join(' ')}`);
    }

    if ('refusal' in ready) {
        for (const m of ready.refusal) {
            host.write(encode(m));
        }
        host.exit(2);
        return;
    }
    // Claude names its transcripts' folder from the directory it runs in, as getcwd gives it: the path resolved.
    let cwd = ready.args.cwd;
    try {
        cwd = realpathSync(cwd);
    } catch {
        // the driver's own checks refuse a directory that is not there; the name is then only not found
    }
    host.title = new SessionTitle(kTitleFiles, `${ready.account.configDir}/projects`, cwd);
    const driver = new Driver(host, ready.args);
    process.stdout.on('error', () => { host.exit(1); });
    driver.start();
    process.stdin.on('data', (chunk: Buffer) => { driver.feed(chunk); });
    process.stdin.on('end', () => { driver.end(); });
    process.stdin.on('error', () => { driver.end(); });
}

/** The real files, for SessionTitle: a file that cannot be opened or read is not there. */
const kTitleFiles: TitleFiles = {
    read(path, from, max) {
        let fd: number;
        try {
            fd = openSync(path, 'r');
        } catch {
            return undefined;
        }
        try {
            const out = Buffer.alloc(max);
            let got = 0;
            while (got < max) {
                const n = readSync(fd, out, got, max - got, from + got);
                if (n === 0) break;
                got += n;
            }
            return out.subarray(0, got);
        } catch {
            return undefined;
        } finally {
            closeSync(fd);
        }
    },
    list(dir) {
        try {
            return readdirSync(dir);
        } catch {
            return [];
        }
    },
};
