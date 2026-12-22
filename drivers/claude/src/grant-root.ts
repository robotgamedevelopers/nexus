// A directory the wall grants an AI to write: its own directory, its memory directory, its temporary directory, a
// configured write directory. The server names each, and each is granted by that name at every start. Whoever writes
// inside a directory could once move it away and leave a link at its name, so one is granted only while it is the
// directory itself: no link at its name or in its path (its own real path), a directory, owned by the person nexus
// runs as. One that is not is never resolved and granted as what it names: the start is refused, with the directory
// and the reason. The server makes the same check before it starts the driver (src/policy/host.h grantRootRefusal),
// and the RPC drivers theirs (drivers/rpc/nexus_rpc/wall_dirs.py root_refusal).
//
// Claude builds its own sandbox profile from the directories the driver hands it, and nexus cannot add a rule to it
// that keeps a directory at its name while the AI runs: this check at each start is the guard for Claude's wall.

import { lstatSync, realpathSync } from 'node:fs';

/** What grantRoot reaches the file system through: a seam for the unit tests. */
export interface RootFs {
    /** What stands at `p` itself, no link followed; undefined when nothing is there. */
    lstat: (p: string) => { isDirectory(): boolean; isSymbolicLink(): boolean; uid: number } | undefined;
    /** realpath(3): every link resolved and, on macOS, each component in its case on disk. Throws when it does not resolve. */
    realpath: (p: string) => string;
    /** The user nexus runs as; undefined where there is none to compare (not POSIX). */
    uid: number | undefined;
    platform: string;
}

export const realRootFs: RootFs = {
    lstat: (p) => {
        try {
            return lstatSync(p);
        } catch (e) {
            const code = (e as { code?: unknown }).code;
            if (code === 'ENOENT' || code === 'ENOTDIR') return undefined;
            throw e;
        }
    },
    realpath: (p) => realpathSync.native(p),
    uid: process.getuid?.(),
    platform: process.platform,
};

/** macOS's own links at the root, which only the system writes: a path through one is its real path under /private. */
const kDarwinAliases = ['/tmp', '/var', '/etc'] as const;

/**
 * Whether the path `named` is its own real path when the file system resolves it to `real`: the same, or on macOS the
 * same but for the system's own links at the root (/tmp, /var and /etc, each in /private) and the case of its letters,
 * which name the same directory there.
 */
export function isOwnRealPath(named: string, real: string, platform: string): boolean {
    if (real === named) return true;
    if (platform !== 'darwin') return false;
    const aliased = kDarwinAliases.some((a) => named === a || named.startsWith(`${a}/`)) ? `/private${named}` : named;
    return real.toLowerCase() === named.toLowerCase() || real.toLowerCase() === aliased.toLowerCase();
}

/**
 * Where `named` resolves to `real` with isOwnRealPath only by macOS's aliases and the case of its letters, the first
 * component of the name that is a symbolic link (or is not there), or undefined. Every component is looked at, not only
 * those whose case differs: on a volume that tells case apart (case-sensitive APFS) a link in a component of the same
 * case can lead into a directory spelled in another case (p/q a link to P/q), which the case-blind compare alone would
 * take for the name. A name with no link in it is the directory itself, in whatever case the volume holds it.
 */
export function caseLinkIn(named: string, real: string, fs: Pick<RootFs, 'lstat'>): string | undefined {
    const aliased = kDarwinAliases.some((a) => named === a || named.startsWith(`${a}/`)) && real.startsWith('/private/')
        ? `/private${named}` : named;
    const a = aliased.split('/'), b = real.split('/');
    if (a.length !== b.length) return aliased;
    for (let i = 1; i < a.length; i++) {
        const prefix = a.slice(0, i + 1).join('/');
        if (fs.lstat(prefix)?.isSymbolicLink() !== false) return prefix;
    }
    return undefined;
}

/** A directory the wall may grant, by its real path; or why not; or that nothing is there. */
export type GrantRoot = { real: string } | { why: string } | { missing: true };

/**
 * `dir` as the wall may grant it: `real`, its real path (the name itself, but for macOS's aliases). Else `why`: it is
 * a symbolic link, is not its own real path, is not a directory, or belongs to another user. `missing` when nothing is
 * there (the caller makes it or refuses it itself).
 *
 * What stands at the name is looked at first, no link followed, as the server and the RPC drivers do: a link at the
 * name is refused before the name is resolved and compared, so a link to the same name in another case (on a volume
 * that tells case apart) is never taken for the directory itself. The name is resolved once, here, and `real` is what
 * the wall grants: a caller hands on `real` and never resolves the name again, so what is granted is what was checked
 * however the name changes after.
 */
export function grantRoot(dir: string, fs: RootFs = realRootFs): GrantRoot {
    const named = dir.replace(/\/+$/, '') || '/';
    const at = fs.lstat(named);
    if (at === undefined) return { missing: true };
    if (at.isSymbolicLink()) {
        const to = (() => { try { return fs.realpath(named); } catch { return undefined; } })();
        return { why: `is a symbolic link (to ${to ?? 'nothing that is there'})` };
    }
    if (!at.isDirectory()) return { why: 'is not a directory' };
    if (fs.uid !== undefined && at.uid !== fs.uid) {
        return { why: `belongs to another user (uid ${String(at.uid)}), not the person nexus runs as` };
    }
    let real: string;
    try {
        real = fs.realpath(named);
    } catch (e) {
        const code = (e as { code?: unknown }).code;
        if (code === 'ENOENT' || code === 'ENOTDIR') return { missing: true };
        return { why: `does not resolve (${typeof code === 'string' ? code : 'error'})` };
    }
    if (!isOwnRealPath(named, real, fs.platform) || (real !== named && caseLinkIn(named, real, fs) !== undefined)) {
        return { why: `is not its own real path (it is ${real}: a link stands in its path)` };
    }
    return { real };
}

/** The rule, as a refusal says it after the directory and the reason. */
export const kGrantRootRule = 'the wall grants a directory only as itself, owned by the person nexus runs as, and never '
    + 'what a link names';

/** How a refusal says to fix it; `setting` is the directory's name in ais.json ("dir", "memory"). */
export function grantRootFix(setting: string): string {
    return `put the directory itself at that name, or name the real directory as its "${setting}" in ais.json `
        + '(docs/accounts.md), and start it again';
}
