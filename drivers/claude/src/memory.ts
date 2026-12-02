// An AI's memory: one directory that belongs to the AI, the same on every account it runs on and in every directory it
// works in (docs/accounts.md, "Where an AI's memory lives"). The server names it with --memory-dir: ais.json's
// "memory" for the AI when it gives one (a directory the AI already keeps its memory in), else nexus's own place for
// it, ~/.nexus/server/ais/<AI>/memory. The driver hands it to Claude as its auto-memory directory
// (autoMemoryDirectory, main.ts), and the wall lets the AI read and write that one directory and nothing around it
// (wall.ts wallOptions). Never a copy: every account's Claude reads and writes the one directory. The one carry: an
// AI that kept memory on its account before this (Claude's default, <config>/projects/<cwd slug>/memory) has it
// copied into nexus's own place for its memory while that is still empty (adoptAccountMemory), so it never wakes
// without what it remembered.

import { chmodSync, constants, copyFileSync, lstatSync, mkdirSync, readdirSync, realpathSync, statSync } from 'node:fs';
import { isAbsolute } from 'node:path';

import type { Settings } from '@anthropic-ai/claude-agent-sdk';

import { accountsDir, isAccountName } from './account.js';

/** Where nexus keeps each AI's own state under HOME: the server's (src/server/home.h kAIsUnderHome). */
export const kAIsUnderHome = '.nexus/server/ais';

/** nexus's own place for the AI `name`'s memory under `home`, used when ais.json names none. */
export function defaultMemoryDir(home: string, name: string): string {
    return `${home.replace(/\/+$/, '')}/${kAIsUnderHome}/${name}/memory`;
}

/** Whether `dir` is nexus's own place for an AI's memory under `home`: the one form the driver makes when missing. */
export function isDefaultMemoryDir(dir: string, home: string): boolean {
    const top = `${home.replace(/\/+$/, '')}/${kAIsUnderHome}/`;
    if (!dir.startsWith(top) || !dir.endsWith('/memory')) {
        return false;
    }
    const name = dir.slice(top.length, dir.length - '/memory'.length);
    return isAccountName(name);
}

/** Why a start is refused over its memory directory, and how to fix it. */
export interface MemoryRefusal {
    cause: string;
    fix: string;
}

function codeOf(e: unknown): string {
    const code = (e as { code?: unknown }).code;
    return typeof code === 'string' ? code : '';
}

function under(p: string, root: string): boolean {
    return p === root || root === '/' || p.startsWith(`${root}/`);
}

/**
 * Why `dir`, resolved, cannot be an AI's memory with HOME `home` (as resolved), or undefined: never the root, the home
 * directory or a directory above it, ~/.ssh or anything in it, the logins' directory or anything in it, or any of
 * ~/.nexus but nexus's own place for an AI's memory.
 */
export function memoryDirRefusal(dir: string, home: string): string | undefined {
    const h = home.replace(/\/+$/, '');
    if (dir === '/' || under(h, dir)) {
        return `${dir} is ${dir === h ? 'the home directory' : 'the root or above the home directory'}`;
    }
    if (under(dir, `${h}/.ssh`)) {
        return `${dir} is in ~/.ssh`;
    }
    if (under(dir, accountsDir(h))) {
        return `${dir} is in the logins' directory, which no AI reaches`;
    }
    if (under(dir, `${h}/.nexus`) && !isDefaultMemoryDir(dir, h)) {
        return `${dir} is in ~/.nexus, where only nexus's own place for an AI's memory (~/${kAIsUnderHome}/<AI>/memory) may be`;
    }
    return undefined;
}

/** What openMemoryDir reaches the file system through: a seam for the unit tests. */
export interface MemoryFs {
    realpath(p: string): string;
    isDirectory(p: string): boolean | undefined;    // undefined: nothing there
    mkdir(p: string): void;                          // with its parents, mode 0700
    ownedByOther(p: string): boolean;
}

export const realMemoryFs: MemoryFs = {
    realpath: (p) => realpathSync(p),
    isDirectory(p) {
        try {
            return statSync(p).isDirectory();
        } catch (e) {
            if (codeOf(e) === 'ENOENT') return undefined;
            throw e;
        }
    },
    mkdir(p) {
        mkdirSync(p, { recursive: true, mode: 0o700 });
    },
    ownedByOther(p) {
        const uid = process.getuid?.();
        return uid !== undefined && statSync(p).uid !== uid;
    },
};

/**
 * The AI's memory directory `dir` (--memory-dir) for HOME `home`, resolved, made first when it is nexus's own place
 * for it and missing (`make`; a check makes nothing and says it would), or why the start is refused. A directory
 * ais.json names must already be there: a mistyped name is refused, never made empty in its place.
 */
export function openMemoryDir(dir: string, home: string, make = true, fs: MemoryFs = realMemoryFs):
    { dir: string } | MemoryRefusal {
    const fix = 'correct the AI\'s "memory" in ais.json, or remove it to use nexus\'s own place for the AI\'s memory '
        + '(docs/accounts.md, "Where an AI\'s memory lives"), and run `nexus-server config reload`';
    if (!isAbsolute(dir) || home === '') {
        return { cause: `the AI's memory directory ${dir} is not an absolute path, or HOME is not set`, fix };
    }
    const realHome = (() => { try { return fs.realpath(home); } catch { return home; } })();
    const nexusOwn = isDefaultMemoryDir(dir, home);
    let kind: boolean | undefined;
    try {
        kind = fs.isDirectory(dir);
    } catch (e) {
        return { cause: `the AI's memory directory ${dir} cannot be reached (${codeOf(e) || 'error'})`, fix };
    }
    if (kind === undefined) {
        if (!nexusOwn) {
            return { cause: `the AI's memory directory ${dir} does not exist`, fix: `make it, or ${fix}` };
        }
        if (!make) {
            return { dir };      // a check: the start makes it
        }
        try {
            fs.mkdir(dir);
        } catch (e) {
            return { cause: `cannot make the AI's memory directory ${dir} (${codeOf(e) || 'error'})`,
                fix: `make it with \`mkdir -p -m 700 ${dir}\`` };
        }
    } else if (!kind) {
        return { cause: `the AI's memory directory ${dir} is not a directory`, fix };
    }
    let real: string;
    try {
        real = fs.realpath(dir);
    } catch (e) {
        return { cause: `the AI's memory directory ${dir} does not resolve (${codeOf(e) || 'error'})`, fix };
    }
    // Checked as given and as resolved: a link must not lead the AI's writes into a place it may not write.
    const why = memoryDirRefusal(dir, home) ?? memoryDirRefusal(real, realHome);
    if (why !== undefined) {
        return { cause: `the AI's memory directory cannot be used: ${why}`, fix };
    }
    if (fs.ownedByOther(real)) {
        return { cause: `the AI's memory directory ${real} belongs to another user`, fix };
    }
    return { dir: real };
}

/**
 * The flag settings Claude starts with, `settings` (the wall's, or none), with `dir` as its auto-memory directory:
 * flag settings come before every settings file, so only a machine's managed policy could put the memory elsewhere.
 */
export function withMemory(settings: Settings | string | undefined, dir: string | undefined): Settings | string | undefined {
    if (dir === undefined) {
        return settings;
    }
    if (typeof settings === 'string') {
        // A settings file's path: the memory cannot be added to it here, and is never dropped quietly.
        throw new Error('the flag settings are a file, so the AI\'s memory directory cannot be given with them');
    }
    return { ...(settings ?? {}), autoMemoryDirectory: dir };
}

/** Claude's own name for a working directory under <config>/projects (its sanitizer: every character but a letter or a
 * digit becomes `-`; past 200 characters Claude adds a hash, which is matched by the 200-character prefix). */
function projectSlug(cwd: string): { name: string; long: boolean } {
    const name = cwd.replace(/[^a-zA-Z0-9]/g, '-');
    return name.length <= 200 ? { name, long: false } : { name: name.slice(0, 200), long: true };
}

/** What adoptAccountMemory reaches the file system through: a seam for the unit tests. */
export interface AdoptFs {
    list(dir: string): string[] | undefined;         // undefined: nothing there
    isFile(p: string): boolean;                      // a regular file, not a link
    copy(from: string, to: string): void;            // never over an existing file, mode 0600
}

export const realAdoptFs: AdoptFs = {
    list(dir) {
        try {
            return readdirSync(dir);
        } catch (e) {
            if (codeOf(e) === 'ENOENT') return undefined;
            throw e;
        }
    },
    isFile: (p) => lstatSync(p).isFile(),
    copy(from, to) {
        copyFileSync(from, to, constants.COPYFILE_EXCL);
        chmodSync(to, 0o600);
    },
};

/**
 * The memory Claude kept for this account and working directory before nexus gave the AI a memory of its own
 * (<config>/projects/<cwd slug>/memory, Claude's default auto-memory directory), carried into nexus's own place for the
 * AI's memory `dir` when that holds nothing yet: the AI wakes with what it remembered, not empty. Copied, never moved,
 * never over a file; a directory ais.json names is the AI's own and is never written. Returns the files carried in, or
 * why the carry failed (the start goes on: the old memory is still where it was).
 */
export function adoptAccountMemory(dir: string, home: string, configDir: string, cwds: readonly string[],
    fs: AdoptFs = realAdoptFs): { adopted: string[]; from?: string } | { error: string } {
    try {
        const realHome = (() => { try { return realpathSync(home); } catch { return home; } })();
        if (!isDefaultMemoryDir(dir, home) && !isDefaultMemoryDir(dir, realHome)) {
            return { adopted: [] };        // a directory ais.json names: the AI's own, never written here
        }
        const here = fs.list(dir);
        if (here !== undefined && here.length > 0) {
            return { adopted: [] };
        }
        const projects = `${configDir.replace(/\/+$/, '')}/projects`;
        for (const cwd of cwds) {
            const slug = projectSlug(cwd);
            let name: string | undefined = slug.name;
            if (slug.long) {
                const found = (fs.list(projects) ?? []).filter((n) => n.startsWith(`${slug.name}-`));
                name = found.length === 1 ? found[0] : undefined;
            }
            if (name === undefined) continue;
            const from = `${projects}/${name}/memory`;
            const files = (fs.list(from) ?? []).filter((f) => fs.isFile(`${from}/${f}`)).sort();
            if (files.length === 0) continue;
            for (const f of files) {
                fs.copy(`${from}/${f}`, `${dir}/${f}`);
            }
            return { adopted: files, from };
        }
        return { adopted: [] };
    } catch (e) {
        return { error: e instanceof Error ? e.message : String(e) };
    }
}
