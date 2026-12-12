// The programs Claude's sandbox needs on Linux and WSL2, bubblewrap (bwrap) and socat (docs/secrets.md, "The token
// wall"). Claude finds them on its PATH; none is installed on the machine for it. nexus's build makes both from pinned
// sources (cmake/sandbox.cmake) into one directory, which nexus-server names to its drivers in NEXUS_SANDBOX_BIN:
//
//   bwrap/bwrap          bubblewrap as nexus built it
//   socat/socat          socat as nexus built it
//
// Ubuntu 24.04 and later restrict unprivileged user namespaces with AppArmor (the sysctl
// kernel.apparmor_restrict_unprivileged_userns is 1): a program makes them only when an AppArmor profile attached to its
// path allows it. A profile attached to a path a login can write hands that login a user namespace with every capability
// in it (put any program there and run it; measured on a fleet bench, 2026-12-12), so on such a kernel the driver uses
// only root's own copy of the two programs, in kRootSandboxDir, where every folder from / down is root's alone and the
// profile (appArmorProfile) is in place, as the fleet's nexus-bwrap-apparmor play installs them. NEXUS_SANDBOX_BIN may
// name that folder or a build's: a build's bwrap is never used there. The driver never runs anything as root and never
// loads a profile; without root's copy it refuses to start, naming the play. It never changes the sysctl. WSL2's kernel
// has no AppArmor, and nexus's bwrap runs there as it is. macOS's sandbox is the system's, and needs neither program.
//
// On Linux the sandbox also needs ~/.bashrc and ~/.gitconfig to exist: Claude's sandbox keeps commands from writing
// them, and holds one that is missing in a way that every bash or git command then fails on ("Permission denied";
// measured in CI on Ubuntu and WSL2). sandboxHomeFiles makes each one that is missing, empty, which bash and git read as
// they read none.

import { createHash } from 'node:crypto';
import { closeSync, constants, existsSync, lstatSync, openSync, readFileSync, realpathSync } from 'node:fs';

/** The variable nexus-server sets to its build's sandbox tools directory (src/server/main.cpp). */
export const kSandboxBinVariable = 'NEXUS_SANDBOX_BIN';
/** 1 when AppArmor lets only programs with a profile make user namespaces (Ubuntu 24.04 and later). */
export const kRestrictUserns = '/proc/sys/kernel/apparmor_restrict_unprivileged_userns';
/** Where the profiles AppArmor loads at boot live. */
export const kAppArmorDir = '/etc/apparmor.d';
/**
 * Where root's own copy of bwrap and socat lives on a kernel that restricts user namespaces, laid out as a build's
 * sandbox/ is (bwrap/bwrap, socat/socat): the fleet's nexus-bwrap-apparmor play installs it and its profile.
 */
export const kRootSandboxDir = '/usr/local/libexec/nexus/sandbox';

/** What the driver needs of the machine to set up the sandbox: a seam for the unit tests. */
export interface ToolsSystem {
    exists(path: string): boolean;
    /** The file's text, or undefined when it cannot be read. */
    read(path: string): string | undefined;
    /** The path with every link resolved, or the path as given when it cannot be. */
    realpath(path: string): string;
    /** What is at `path` itself (a link is not followed): its owner, mode and kind, or undefined when nothing is. */
    node(path: string): { uid: number; mode: number; kind: 'dir' | 'file' | 'link' } | undefined;
}

export const realToolsSystem: ToolsSystem = {
    exists: (path) => existsSync(path),
    read: (path) => {
        try {
            return readFileSync(path, 'utf8');
        } catch {
            return undefined;
        }
    },
    realpath: (path) => {
        try {
            return realpathSync(path);
        } catch {
            return path;
        }
    },
    node: (path) => {
        try {
            const st = lstatSync(path);
            const kind = st.isSymbolicLink() ? 'link' : st.isDirectory() ? 'dir' : st.isFile() ? 'file' : undefined;
            return kind === undefined ? undefined : { uid: st.uid, mode: st.mode & 0o7777, kind };
        } catch {
            return undefined;
        }
    },
};

/**
 * The AppArmor profile for root's copy of bwrap at `bwrap`: its name, and the text the fleet's nexus-bwrap-apparmor play
 * writes (its template, rendered). It allows userns to that one path and stacks `<name>-walled`, which denies userns,
 * onto everything bwrap runs: no command the sandbox runs makes a namespace of its own.
 */
export function appArmorProfile(bwrap: string): { name: string; text: string } {
    const name = `nexus-bwrap-${createHash('sha256').update(bwrap).digest('hex').slice(0, 16)}`;
    const rules = ['allow capability,', 'allow file rwlkm /{**,},', 'allow network,', 'allow unix,', 'allow ptrace,', 'allow signal,',
        'allow mqueue,', 'allow io_uring,'];
    const mounts = ['allow mount,', 'allow umount,', 'allow pivot_root,', 'allow dbus,'];
    const text = [
        `# nexus: lets ${bwrap}, root's own copy of nexus's bubblewrap, make the user namespaces its sandbox needs.`,
        `# Everything it runs is stacked with ${name}-walled, which denies userns: no command it sandboxes makes one.`,
        'abi <abi/4.0>,',
        'include <tunables/global>',
        '',
        `profile ${name} "${bwrap}" flags=(attach_disconnected,mediate_deleted) {`,
        ...[...rules, 'allow userns,', ...mounts, `allow pix /** -> &${name}//&${name}-walled,`].map((r) => `  ${r}`),
        '}',
        '',
        `profile ${name}-walled flags=(attach_disconnected,mediate_deleted) {`,
        ...[...rules, ...mounts, `allow pix /** -> &${name}-walled,`, 'audit deny userns,'].map((r) => `  ${r}`),
        '}',
        '',
    ].join('\n');
    return { name, text };
}

/** Characters AppArmor reads in a path as a pattern, or that end the quoted path. */
const kNotLiteral = /["\\*?[\]{}^\n\r\0]/;

export type SandboxTools =
    | { path: string | undefined; did?: string }
    | { cause: string; fix: string };

/**
 * The PATH Claude gets so its sandbox finds bwrap and socat: `path` (undefined: leave PATH as it is, off Linux), and in
 * `did` the one line saying so when it is root's own copy rather than NEXUS_SANDBOX_BIN's; or why the sandbox cannot
 * run here, which refuses the start rather than run the AI unwalled. It reads and runs nothing but lstat and reads, so a
 * check (check.ts) gets the start's own answer.
 */
export function sandboxTools(platform: NodeJS.Platform, env: Readonly<Record<string, string | undefined>>,
    sys: ToolsSystem = realToolsSystem): SandboxTools {
    if (platform !== 'linux') {
        return { path: undefined };
    }
    const dir = env[kSandboxBinVariable];
    if (dir === undefined || dir === '') {
        return { cause: `${kSandboxBinVariable} is not set, so the sandbox's bwrap and socat cannot be found`,
            fix: 'start the driver from nexus-server, which sets it to its build\'s sandbox tools (cmake/sandbox.cmake)' };
    }
    const bwrapDir = `${dir}/bwrap`;
    const socatDir = `${dir}/socat`;
    for (const program of [`${bwrapDir}/bwrap`, `${socatDir}/socat`]) {
        if (!sys.exists(program)) {
            return { cause: `the sandbox's ${program} is missing`,
                fix: 'build nexus-server again (cmake --build), which builds the sandbox tools beside it' };
        }
    }
    const pathOf = (d: string): string => {
        const rest = env['PATH'];
        return [`${d}/bwrap`, `${d}/socat`, ...(rest === undefined || rest === '' ? [] : [rest])].join(':');
    };
    if (sys.read(kRestrictUserns)?.trim() !== '1') {
        return { path: pathOf(dir) };
    }
    // A kernel that restricts user namespaces: root's own copy, profiled, and nothing else; nothing is run as root.
    const why = rootCopyRefusal(dir, sys);
    if (why === undefined) {
        return { path: pathOf(dir) };
    }
    if (dir !== kRootSandboxDir && rootCopyRefusal(kRootSandboxDir, sys) === undefined) {
        return { path: pathOf(kRootSandboxDir), did: `this kernel restricts user namespaces: Claude's sandbox runs root's own bwrap `
            + `and socat in ${kRootSandboxDir}, not ${dir}'s (${why})` };
    }
    return { cause: 'this kernel\'s AppArmor lets a program make the user namespaces the sandbox needs only with a profile '
        + `(kernel.apparmor_restrict_unprivileged_userns = 1), and nexus runs only a bwrap that is root's alone with its profile: `
        + `${dir}'s ${why}, and ${kRootSandboxDir} has no such copy (${rootCopyRefusal(kRootSandboxDir, sys) ?? ''})`,
        fix: `install root's copy and its profile with the fleet's play: nova-fleet nexus-bwrap-apparmor -- -l <this machine>` };
}

/**
 * Why `dir`'s bwrap and socat are not root's own profiled copy, or undefined when they are: every folder from / down to
 * each program, and the program, is root's and writable by no group or other, none is a link, the path is a literal
 * AppArmor reads as itself, and the profile for that bwrap is in kAppArmorDir.
 */
function rootCopyRefusal(dir: string, sys: ToolsSystem): string | undefined {
    const bwrap = `${dir}/bwrap/bwrap`;
    if (kNotLiteral.test(bwrap) || !bwrap.startsWith('/')) {
        return `bwrap path ${JSON.stringify(bwrap)} is not a plain absolute path`;
    }
    for (const program of [bwrap, `${dir}/socat/socat`]) {
        const parts = program.split('/').filter((p) => p !== '');
        for (let i = 0; i <= parts.length; i++) {
            const at = i === 0 ? '/' : `/${parts.slice(0, i).join('/')}`;
            const n = sys.node(at);
            if (n === undefined) {
                return `${at} is missing`;
            }
            if (n.kind === 'link' || n.uid !== 0 || (n.mode & 0o022) !== 0) {
                return `${at} is not root's alone (${n.kind}, uid ${n.uid}, mode 0${n.mode.toString(8)}): a profile on it would hand `
                    + 'whoever can change it a user namespace';
            }
        }
    }
    const { name } = appArmorProfile(bwrap);
    if (!sys.exists(`${kAppArmorDir}/${name}`)) {
        return `its profile ${kAppArmorDir}/${name} is not in place`;
    }
    return undefined;
}

/** What the driver needs to make a file: a seam for the unit tests. */
export interface HomeFs {
    exists(path: string): boolean;
    /** Makes `path` empty, mode 0644, only if nothing is there: false when something is, or it cannot. */
    createEmpty(path: string): boolean;
}

export const realHomeFs: HomeFs = {
    exists: (path) => existsSync(path),
    createEmpty: (path) => {
        try {
            closeSync(openSync(path, constants.O_CREAT | constants.O_EXCL | constants.O_WRONLY | constants.O_NOFOLLOW, 0o644));
            return true;
        } catch {
            return false;
        }
    },
};

/** The files under HOME that Claude's sandbox on Linux needs to exist, or every bash or git command in it fails. */
export const kSandboxHomeFiles = ['.bashrc', '.gitconfig'] as const;

/**
 * Makes each of kSandboxHomeFiles under `home` that is missing (Linux only): the ones it made, or, when one is missing
 * and cannot be made, the refusal that names it (the start is refused then, rather than every command failing later
 * with "Permission denied"). A check (`check`, check.ts) makes none: `made` is then the ones a start would make.
 */
export function sandboxHomeFiles(platform: NodeJS.Platform, home: string, fs: HomeFs = realHomeFs, check = false):
    { made: string[] } | { cause: string; fix: string } {
    if (platform !== 'linux' || home === '') {
        return { made: [] };
    }
    const made: string[] = [];
    for (const name of kSandboxHomeFiles) {
        const path = `${home}/${name}`;
        if (fs.exists(path)) {
            continue;
        }
        if (check || fs.createEmpty(path)) {
            made.push(path);
        } else if (!fs.exists(path)) {
            return { cause: `${path} is missing and the driver cannot make it; Claude's sandbox on Linux needs it to exist, `
                + 'or every bash and git command in it fails', fix: `make it, empty: touch ${path}` };
        }
    }
    return { made };
}
