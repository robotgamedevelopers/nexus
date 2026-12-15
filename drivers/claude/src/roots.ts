// The root rule (docs/policy.md, "No command acts on a root"): no command an AI runs acts on the root directory,
// the home directory, /Users, /Volumes, /Library, /System, or a directory above the AI's own. Owner, 2026-11-30, after
// an AI's `find / -name tla2tools.jar` walked the disk and put up macOS's "access your Apple Music" prompt: "find / is
// explicitly forbidden" and "also anything that acts on the root dir is forbidden". The allow-list wall (wall.ts,
// tools/sandbox) is what keeps such a command from reaching a private folder; this rule refuses it before it runs,
// with the reason, so the AI learns to locate a tool with `command -v` or a known path instead.
//
// The same rule is drivers/rpc/nexus_rpc/roots.py and tools/nova/roots.go; tests/wall/root-commands.txt is the
// corpus all three answer. It reads text, resolved by spelling (`..`, `~`, $HOME, the /System/Volumes/Data firmlink)
// and, where the path is on disk, by where it resolves.

import { realpathSync } from 'node:fs';
import { isAbsolute, posix } from 'node:path';

/** The roots no command acts on, beside HOME and every directory above the AI's own. */
export const kForbiddenRoots = ['/', '/Users', '/Volumes', '/Library', '/System', '/home', '/private', '/private/var'] as const;

/** The data volume's firmlink prefix on macOS: /System/Volumes/Data/X is X. */
const kFirmlink = '/System/Volumes/Data';

/** The words of the rule, in the message every refusal gives and in the AIs' standing instructions. */
export const kRootRuleText = 'nexus forbids any command that acts on the root directory, the home directory, /Users, '
    + '/Volumes, /Library, /System or a directory above your own (find, ls, du, stat, cd, globs such as /*, and mdfind '
    + 'anywhere): such a walk reaches private folders and puts up macOS privacy prompts. Locate a program with '
    + '`command -v <name>` or a known path, and search only inside your own directory or /tmp.';

/** The search tools whose first operand is a pattern. */
const kSearchTools = new Set(['grep', 'egrep', 'fgrep', 'rg', 'ag']);
const kShells = new Set(['sh', 'bash', 'zsh', 'dash']);
const kCmdWrappers = new Set(['env', 'command', 'exec', 'nohup', 'nice', 'time', 'builtin']);
const kEnvAssign = /^[A-Za-z_][A-Za-z0-9_]*=/;

/** One simple command's words. */
interface Simple { words: string[] }

/**
 * The simple commands of a shell line, words unquoted: split on ; & | ( ) and newlines, quotes kept together, a
 * here-document's body dropped (it is data, not a command).
 */
export function simpleCommands(line: string): Simple[] {
    const out: Simple[] = [];
    let words: string[] = [];
    let word = '';
    let inWord = false;
    let heredoc: string | undefined;
    const flush = (): void => {
        if (inWord) words.push(word);
        word = '';
        inWord = false;
    };
    const end = (): void => {
        flush();
        if (words.length > 0) out.push({ words });
        words = [];
    };
    for (let i = 0; i < line.length; i++) {
        const c = line.charAt(i);
        if (c === '\n' && heredoc !== undefined) {
            end();
            const close = new RegExp(`\\n[\\t ]*${heredoc.replace(/[.*+?^${}()|[\]\\]/g, '\\$&')}[\\t ]*(\\n|$)`);
            const m = close.exec(line.slice(i));
            i = m === null ? line.length : i + m.index + m[0].length - 1;
            heredoc = undefined;
            continue;
        }
        if (c === '#' && !inWord) {
            const nl = line.indexOf('\n', i);
            i = nl < 0 ? line.length : nl - 1;
        } else if (c === '\\' && i + 1 < line.length) {
            word += line.charAt(++i);
            inWord = true;
        } else if (c === '\'') {
            const close = line.indexOf('\'', i + 1);
            const stop = close < 0 ? line.length : close;
            word += line.slice(i + 1, stop);
            inWord = true;
            i = stop;
        } else if (c === '"') {
            inWord = true;
            let j = i + 1;
            while (j < line.length) {
                if (line.charAt(j) === '\\' && j + 1 < line.length && '"\\$`'.includes(line.charAt(j + 1))) {
                    word += line.charAt(j + 1);
                    j += 2;
                    continue;
                }
                if (line.charAt(j) === '"') break;
                word += line.charAt(j);
                j++;
            }
            i = j;
        } else if (c === '<' && line[i + 1] === '<' && line[i + 2] !== '<') {
            flush();
            const m = /^<<-?\s*['"]?([A-Za-z_][A-Za-z0-9_]*)['"]?/.exec(line.slice(i));
            if (m) {
                heredoc = m[1];
                i += m[0].length - 1;
            } else {
                i++;
            }
        } else if (';&|()`\n'.includes(c)) {
            end();
        } else if (c === ' ' || c === '\t') {
            flush();
        } else {
            word += c;
            inWord = true;
        }
    }
    end();
    return out;
}

/** Where a path spelling lands from `cwd`: ~ and $HOME expanded, `..` taken, the firmlink folded, a link resolved. */
export function landing(raw: string, cwd: string, home: string, realpath: (p: string) => string = realpathSync): string {
    let p = raw;
    if (p.startsWith('${HOME') && p.length > '${HOME'.length) {
        if (p === '${HOME}' || p.startsWith('${HOME}/')) {
            p = home + p.slice('${HOME}'.length);
        } else if (!/^[A-Za-z0-9_]/.test(p.slice('${HOME'.length))) {
            p = home;
        }
    } else {
        for (const h of ['$HOME', '~']) {
            if (p === h || p.startsWith(`${h}/`)) {
                p = home + p.slice(h.length);
                break;
            }
        }
        if (p.startsWith('~') && p !== '~' && !p.startsWith('~/')) {
            p = home;
        }
    }
    let at = posix.resolve(cwd, p);
    try {
        at = realpath(at);
    } catch {
        // Not on disk: its spelling is where it lands.
    }
    if (at === kFirmlink) return '/';
    if (at.startsWith(`${kFirmlink}/`)) at = at.slice(kFirmlink.length);
    return at;
}

/** The directory a word names as a path, or undefined when it is not one: a glob's fixed part, a flag's value. */
function pathOf(word: string): string | undefined {
    let w = word;
    const eq = w.indexOf('=');
    if (w.startsWith('-') && eq > 0) w = w.slice(eq + 1);
    if (!/^(\/|~|\.|\$HOME|\$\{HOME)/.test(w)) return undefined;
    let glob = -1;
    for (let idx = 0; idx < w.length; idx++) {
        const ch = w.charAt(idx);
        if (ch === '*' || ch === '?' || ch === '[' || (ch === '{' && (idx === 0 || w.charAt(idx - 1) !== '$'))) {
            glob = idx;
            break;
        }
    }
    if (glob >= 0) {
        const fixed = w.slice(0, glob);
        w = fixed.endsWith('/') ? (fixed === '/' ? '/' : fixed.slice(0, -1)) : posix.dirname(fixed || '.');
    }
    return w;
}

/**
 * Why the rule refuses a shell line run in `cwd` by the AI whose directory is `aiDir`, or undefined. HOME is `home`.
 */
function unwrapCommand(words: string[]): string[] {
    let i = 0;
    while (i < words.length) {
        const cur = words[i] ?? '';
        if (kEnvAssign.test(cur)) {
            i++;
            continue;
        }
        const base = posix.basename(cur);
        if (!kCmdWrappers.has(base)) break;
        i++;
        while (i < words.length) {
            const w = words[i] ?? '';
            if (w === '--') {
                i++;
                break;
            }
            if (base === 'env' && kEnvAssign.test(w)) {
                i++;
                continue;
            }
            if (w.startsWith('-')) {
                i++;
                if ((w === '-u' || w === '-C' || w === '-S' || w === '-n') && i < words.length) i++;
                continue;
            }
            break;
        }
    }
    return words.slice(i);
}

function hasExplicitSearchPatternFlag(args: string[]): boolean {
    for (const w of args) {
        if (w === '--') break;
        if (w.startsWith('-e') || w.startsWith('-f') || w === '--regexp' || w.startsWith('--regexp=') ||
            w === '--file' || w.startsWith('--file=')) {
            return true;
        }
    }
    return false;
}

export function rootRefusal(line: string, cwd: string, aiDir: string, home: string,
    realpath: (p: string) => string = realpathSync, depth = 0): string | undefined {
    const refuse = (what: string): string => `${kRootRuleText} (refused: ${what})`;
    if (line.includes('\0') || cwd.includes('\0') || aiDir.includes('\0') || home.includes('\0')) {
        return refuse('command or path contains embedded NUL byte');
    }
    const resolveDir = (p: string): string => {
        try { return realpath(p); } catch { return p; }
    };
    const own = resolveDir(aiDir);
    const forbidden = (at: string): boolean => {
        if ((kForbiddenRoots as readonly string[]).includes(at)) return true;
        if (at === home || at === resolveDir(home)) return true;
        // A directory above the AI's own: walking it walks the AI's neighbours and what is above them.
        return at !== own && (at === '/' || own.startsWith(`${at}/`));
    };
    let here = landing(cwd, '/', home, realpath);
    if (forbidden(here)) return refuse(`the command would run in ${here}`);
    for (const { words: rawWords } of simpleCommands(line)) {
        const words = unwrapCommand(rawWords);
        if (words.length === 0) continue;
        const name = posix.basename(words[0] ?? '');
        if (name === 'mdfind') return refuse('mdfind searches the whole machine');
        if (kShells.has(name) && depth < 8) {
            for (let k = 1; k + 1 < words.length; k++) {
                const fl = words[k] ?? '';
                if (fl === '--') break;
                if (fl.startsWith('-') && !fl.startsWith('--') && fl.includes('c')) {
                    const why = rootRefusal(words[k + 1] ?? '', here, aiDir, home, realpath, depth + 1);
                    if (why !== undefined) return why;
                    break;
                }
            }
        }
        if (name === 'cd' || name === 'pushd') {
            const target = words.slice(1).find((w) => !w.startsWith('-'));
            const at = landing(target ?? '~', here, home, realpath);
            if (forbidden(at)) return refuse(`${words.join(' ')} goes to ${at}`);
            here = at;
            continue;
        }
        // A search tool's first operand is its pattern, not a path (grep -rn "/Users" . searches the AI's own files).
        const args = words.slice(1);
        if (kSearchTools.has(name) && !hasExplicitSearchPatternFlag(args)) {
            const at = args.findIndex((w) => !w.startsWith('-'));
            if (at >= 0) args.splice(at, 1);
        }
        for (const w of args) {
            let p = pathOf(w);
            if (p === undefined) {
                // A bare name is a path only where one is on disk: a link named `up` to / is the root.
                if (w.startsWith('-') || w.includes('=')) continue;
                try {
                    realpath(posix.resolve(here, w));
                } catch {
                    continue;
                }
                p = w;
            }
            const at = landing(p, here, home, realpath);
            if (forbidden(at)) return refuse(`${w} is ${at}`);
        }
    }
    return undefined;
}

/**
 * Why the rule refuses a tool call, or undefined: a shell's command, and every path or pattern a file tool opens or
 * searches (Glob's `/**` pattern searches /).
 */
export function rootToolRefusal(tool: string, input: Record<string, unknown>, cwd: string, aiDir: string, home: string,
    realpath: (p: string) => string = realpathSync): string | undefined {
    const command = input['command'];
    if (typeof command === 'string' && /^(Bash|BashOutput|Monitor)$|shell|exec/i.test(tool)) {
        const why = rootRefusal(command, cwd, aiDir, home, realpath);
        if (why !== undefined) return why;
    }
    const words: string[] = [];
    for (const key of ['path', 'file_path', 'notebook_path', 'pattern', 'glob', 'directory', 'dir']) {
        const v = input[key];
        if (typeof v !== 'string' || v === '') continue;
        // A Grep pattern is a regular expression, not a path: only a path-shaped one, for the tools that take a path.
        if (key === 'pattern' && !/^(Glob|LS)$/.test(tool)) continue;
        if (key === 'pattern' && !isAbsolute(v) && !v.startsWith('~')) continue;
        words.push(v);
    }
    if (words.length === 0) return undefined;
    return rootRefusal(['ls', ...words.map((w) => `'${w.replace(/'/g, '')}'`)].join(' '), cwd, aiDir, home, realpath);
}
