// The one Claude the driver runs: the person's own `claude`, named by --claude in the drivers file (nexus-server setup
// writes it there, the same path as `claude` in the server's config, which the sign-in helper and the server's own
// lookups run). A drivers file from before setup named it has no --claude: the driver then runs the server's
// configured claude (--auth-claude), else the person's claude on the PATH or where its installers put it
// (findClaude). The driver installs no Claude of its own (the SDK's per-platform package is an optional dependency
// setup leaves out, npm ci --omit=optional), so a start with no Claude named or found, or with one that does not
// answer `--version` with a version it can read, is refused before anything else runs, and never falls back to the SDK's.
//
// The version: the walls (the token handed over on a descriptor and closed, the sandbox settings, the limit) and the
// stream the driver reads were measured on Claude Code kMeasuredClaude, the version the pinned SDK was built with (its
// package.json `claudeCodeVersion`, which a unit test holds this to). An older Claude is refused: nexus does not know
// that it keeps those walls, and a wall it cannot keep is one it does not start without (fail closed). A newer one
// starts; a stream message it does not know is skipped, as the protocol skips any.

import { spawn, spawnSync } from 'node:child_process';
import { accessSync, constants as fsConstants, statSync } from 'node:fs';
import { constants as osConstants } from 'node:os';
import { delimiter, isAbsolute, join } from 'node:path';

import type { CheckFields } from './protocol.js';

/** The Claude Code version the driver's walls and stream were measured on: the pinned SDK's claudeCodeVersion. */
export const kMeasuredClaude = '2.1.322';

/** How long `<claude> --version` may take at a start. Past it the version is unknown, never a refusal: a loaded machine
 * is slower, not broken (Glenn, 2026-12-12: "We shouldn't be red because we are overloaded. We should just be slower."),
 * so the start goes on (run.ts prepare). 60 s, the outer limit he set; it was 10 s. */
export const kClaudeDeadlineMs = 60_000;

/** How `<claude> --version` ended: it could not start (the errno's name), a signal, an exit status and what it printed, or the deadline. */
export type VersionRun = { error: string } | { signal: number } | { status: number; out: string } | 'timeout';

/** Why the Claude named cannot be the one this driver runs, with the check's fields (docs/driver-protocol.md). */
export interface ClaudeRefusal {
    cause: string;
    fix: string;
    fields: CheckFields;
}

const kReasons: Readonly<Record<string, string>> = {
    EACCES: 'Permission denied',
    ENOENT: 'No such file or directory',
    ENOTDIR: 'Not a directory',
    ELOOP: 'Too many levels of symbolic links',
    EPERM: 'Operation not permitted',
};

/** The version `claude --version` printed ("2.1.322 (Claude Code)"), or undefined when its first line starts with none. */
export function versionOf(out: string): string | undefined {
    const m = /^\s*(\d+)\.(\d+)\.(\d+)(?![\d.])/.exec(out);
    return m === null ? undefined : `${m[1]}.${m[2]}.${m[3]}`;
}

/** Whether version `a` is older than `b` (both major.minor.patch). */
export function olderThan(a: string, b: string): boolean {
    const x = a.split('.').map(Number);
    const y = b.split('.').map(Number);
    for (let i = 0; i < 3; i++) {
        const d = (x[i] ?? 0) - (y[i] ?? 0);
        if (d !== 0) return d < 0;
    }
    return false;
}

const kInstall = 'install Claude Code (`curl -fsSL https://claude.ai/install.sh | bash`) and name it with --claude <path> in '
    + 'this AI\'s line of nexus-server\'s drivers file (nexus-server setup writes it there)';

/** The folders Claude Code's installers put `claude` in, looked in after the PATH's own: HOME's first. */
export function claudeFolders(home: string | undefined): string[] {
    const own = home !== undefined && isAbsolute(home) ? [join(home, '.local', 'bin'), join(home, '.claude', 'local')] : [];
    return [...own, '/opt/homebrew/bin', '/usr/local/bin', '/usr/bin'];
}

/**
 * The person's own claude when --claude names none (a drivers file written before setup named it): the first
 * `claude` this process may run in the PATH's absolute folders, then in claudeFolders. Undefined when there is none.
 */
export function findClaude(pathEnv: string | undefined, home: string | undefined,
    runnable: (path: string) => boolean): string | undefined {
    const folders = [...(pathEnv ?? '').split(delimiter).filter((d) => isAbsolute(d)), ...claudeFolders(home)];
    for (const folder of new Set(folders)) {
        const path = join(folder, 'claude');
        if (runnable(path)) return path;
    }
    return undefined;
}

/** findClaude on this process's PATH and HOME. */
export function findClaudeHere(): string | undefined {
    return findClaude(process.env['PATH'], process.env['HOME'], (path) => {
        try {
            accessSync(path, fsConstants.X_OK);
            return statSync(path).isFile();
        } catch {
            return false;
        }
    });
}

/**
 * The Claude a start runs: the one --claude names; with none, a verified account's --auth-claude (the server's
 * configured `claude`, the one it signs in with); with neither, the one `find` finds (findClaude). Undefined: none.
 */
export function claudeToRun(claudePath: string | undefined, authClaude: string | undefined,
    find: () => string | undefined): string | undefined {
    if (claudePath !== undefined && claudePath !== '') return claudePath;
    if (authClaude !== undefined && authClaude !== '') return authClaude;
    return find();
}

/**
 * Why the arguments name no Claude this driver can run, before anything runs: none named or found (claudeToRun), one
 * not absolute, or a verified account's --auth-claude (the server's configured `claude`) naming another. Undefined
 * when they name one.
 */
export function claudeArgumentRefusal(claudePath: string | undefined, authClaude: string | undefined): ClaudeRefusal | undefined {
    if (claudePath === undefined || claudePath === '') {
        return { cause: 'no Claude executable is named with --claude, and none is on the PATH or in '
            + '~/.local/bin, ~/.claude/local, /opt/homebrew/bin, /usr/local/bin or /usr/bin: the driver installs none of '
            + 'its own', fix: kInstall, fields: {} };
    }
    if (!isAbsolute(claudePath)) {
        return { cause: `--claude ${claudePath} is not an absolute path`, fix: kInstall, fields: { path: claudePath } };
    }
    if (authClaude !== undefined && authClaude !== claudePath) {
        return { cause: `two Claude executables are configured: --claude ${claudePath} in the drivers file and ${authClaude} `
            + 'as `claude` in the server\'s config, which signs this account in', fix: 'name the same claude in both: --claude in '
            + 'this AI\'s line of nexus-server\'s drivers file, and `claude <path>` in the server\'s config', fields: { path: claudePath } };
    }
    return undefined;
}

/** Why the Claude at `path` cannot run, from how its `--version` ended: undefined when it is kMeasuredClaude or newer. */
export function claudeVersionRefusal(path: string, run: VersionRun): ClaudeRefusal | undefined {
    const fix = `install a working Claude Code at ${path} (\`${path} update\`), or name another with --claude in this AI's `
        + 'line of nexus-server\'s drivers file';
    if (run === 'timeout') {
        return { cause: `the Claude executable ${path} did not answer --version within ${kClaudeDeadlineMs / 1000} seconds`, fix,
            fields: { path, errno: 'ETIMEDOUT' } };
    }
    if ('error' in run) {
        return { cause: `the Claude executable ${path} could not be started (${kReasons[run.error] ?? run.error})`,
            fix: run.error === 'ENOENT' ? kInstall : fix, fields: { path, errno: run.error } };
    }
    if ('signal' in run) {
        return { cause: `the Claude executable ${path} was ended by signal ${run.signal} when asked for its version`, fix,
            fields: { path, signal: run.signal } };
    }
    if (run.status !== 0) {
        return { cause: `the Claude executable ${path} exited with status ${run.status} when asked for its version`, fix,
            fields: { path, status: run.status } };
    }
    const version = versionOf(run.out);
    if (version === undefined) {
        return { cause: `${path} --version printed no version, so it is not a Claude Code this driver knows`, fix,
            fields: { path } };
    }
    if (olderThan(version, kMeasuredClaude)) {
        return { cause: `the Claude executable ${path} is Claude Code ${version}, older than ${kMeasuredClaude}, the version `
            + 'nexus measured its walls on', fix: `update it: \`${path} update\``, fields: { path } };
    }
    return undefined;
}

function codeOf(e: unknown): string {
    const code = (e as { code?: unknown }).code;
    return typeof code === 'string' && code !== '' ? code : 'EIO';
}

/** The first 4 KiB of what `--version` printed is plenty: one line. */
const kVersionOutput = 4096;

/** Runs `<path> --version` at a start: standard input closed, its error output dropped, ended at the deadline. */
export function runVersionSync(path: string): VersionRun {
    const r = spawnSync(path, ['--version'], { stdio: ['ignore', 'pipe', 'ignore'], timeout: kClaudeDeadlineMs,
        killSignal: 'SIGKILL', maxBuffer: kVersionOutput, encoding: 'utf8' });
    if (r.error !== undefined) {
        const code = codeOf(r.error);
        return code === 'ETIMEDOUT' ? 'timeout' : code === 'ENOBUFS' ? { status: r.status ?? 0, out: r.stdout } : { error: code };
    }
    if (r.signal !== null) {
        return { signal: osConstants.signals[r.signal] };
    }
    return { status: r.status ?? 0, out: r.stdout };
}

/** Runs `<path> --version` for a check: the same, asynchronously, its process group killed at the deadline. */
export function runVersion(path: string, deadlineMs: number): Promise<VersionRun> {
    return runForCheck(path, ['--version'], deadlineMs);
}

/** Runs `<path> <args>` for a check: standard input closed, its error output dropped, the first 4 KiB of what it
 * printed kept, its process group killed at the deadline. */
export function runForCheck(path: string, args: readonly string[], deadlineMs: number): Promise<VersionRun> {
    return new Promise((resolve) => {
        const child = spawn(path, args, { stdio: ['ignore', 'pipe', 'ignore'], detached: true });
        let out = '';
        child.stdout.setEncoding('utf8');
        child.stdout.on('data', (d: string) => { if (out.length < kVersionOutput) out += d; });
        const timer = setTimeout(() => {
            resolve('timeout');
            try {
                if (child.pid !== undefined) process.kill(-child.pid, 'SIGKILL');
            } catch {
                child.kill('SIGKILL');
            }
        }, deadlineMs);
        child.once('error', (e) => { clearTimeout(timer); resolve({ error: codeOf(e) }); });
        child.once('close', (status, signal) => {
            clearTimeout(timer);
            if (signal !== null) {
                resolve({ signal: osConstants.signals[signal] });
            } else {
                resolve({ status: status ?? 0, out });
            }
        });
    });
}
