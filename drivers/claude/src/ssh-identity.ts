// An AI never offers the person's own SSH keys (2026-12-18). AI sessions on the person's Mac run as the person's login,
// whose ~/.ssh holds the person's own keys (id_*). A rule in a brief said never to use them, and an admin AI's
// `ssh -v -F /dev/null root@138.199.242.142` (no -i, no IdentitiesOnly) offered every ~/.ssh/id_* to a new host all the
// same. So the rule is a hook, refused before the command runs, as the kill rule is (nexus-kill.ts).
//
// The rule: a shell command that runs ssh, scp, sftp, rsync over ssh, or git over ssh is refused unless every ssh it
// starts proves which key it offers:
//   - `-F /dev/null`: no config file. ssh's IdentitiesOnly still offers every IdentityFile a matching Host block of
//     ~/.ssh/config names, beside -i (the person's config names ~/.ssh/id_ed25519 under `Host *.tailbd3740.ts.net`), so
//     without it -i and IdentitiesOnly prove nothing;
//   - `-i <key>` (or `-o IdentityFile=<key>`), each key an allowed one: never a file named id_*, anywhere, and under
//     ~/.ssh only the keys on the allow list (kDefaultSshAllow, or the server's ~/.nexus/server/ssh-identities.json);
//   - `-o IdentitiesOnly=yes`: no other key, from the agent or ssh's defaults (~/.ssh/id_*);
//   - no agent forwarding: `-A` or a ForwardAgent other than no is refused outright.
// git: a push, fetch, pull, clone, ls-remote, archive --remote, remote update or submodule update whose repository is
// not plainly local or https (an ssh URL, or a remote's name, whose URL the command does not show) must carry such an
// ssh in GIT_SSH_COMMAND (an env prefix, `env`, or an `export` earlier in the line) or `-c core.sshCommand=...`.
// rsync to host:path must carry one in -e/--rsh (or RSYNC_RSH). A command whose ssh argv cannot be read from its text
// (a variable or array the line does not set) is refused when its name is ssh-like, with that said.
//
// The hook is the unwalled AI's (wall.ts rootHooks: the admin mark, --no-sandbox), whose shell reads ~/.ssh. A walled
// AI's shell cannot read ~/.ssh at all (wall-floor.ts), which is the stronger guard, and its git and bench ssh go
// through nexus's own routes (git-grant.ts, work-routes.ts), so the hook is not on it.
//
// It reads text, as the kill and root rules do: what a script file or a here-document runs is not seen.

import { readFileSync } from 'node:fs';
import { homedir } from 'node:os';
import { isAbsolute, join, posix } from 'node:path';

import { landing, simpleCommands } from './roots.js';

/**
 * The keys under ~/.ssh an AI may name, relative to ~/.ssh, `*` within one path segment: the admin's own, the fleet's
 * recovery key, the localhost key, and every per-AI key nexus issues (policy/ai_login.py: nexus-ai-login/<ai>-pq;
 * broker_tools.py: nexus-git-mas/<ai>; nexus-git-robot/<ai>). id_* is refused whatever the list says.
 */
export const kDefaultSshAllow: readonly string[] = ['rowan-pq', 'rowan', 'fleet-recovery', 'nexus-git-mas/*',
    'nexus-git-robot/*', 'nexus-ai-login/*', 'nova-localhost'];

/** The server's own allow list, replacing the default when present: {"allow": ["rowan-pq", "nexus-git-mas/*", ...]}. */
export const kSshAllowUnderHome = '.nexus/server/ssh-identities.json';

/** The allow list: the server's file when it is there, else kDefaultSshAllow. A file that does not read is an error. */
export function sshAllowList(home: string = homedir(), read: (p: string) => string = (p) => readFileSync(p, 'utf8')):
    readonly string[] {
    let text: string;
    try {
        text = read(join(home, kSshAllowUnderHome));
    } catch (e) {
        if ((e as NodeJS.ErrnoException).code === 'ENOENT') return kDefaultSshAllow;
        throw e;
    }
    const parsed = JSON.parse(text) as unknown;
    const allow = typeof parsed === 'object' && parsed !== null ? (parsed as Record<string, unknown>)['allow'] : undefined;
    if (!Array.isArray(allow) || !allow.every((a) => typeof a === 'string' && a !== '' && !a.startsWith('/')
        && !a.split('/').includes('..'))) {
        throw new Error(`~/${kSshAllowUnderHome} is not {"allow": [paths under ~/.ssh]}`);
    }
    return allow as string[];
}

const kExample = '`ssh -F /dev/null -i ~/.ssh/rowan-pq -o IdentitiesOnly=yes …`';

function refusal(words: readonly string[], why: string, allow: readonly string[]): string {
    const shown = words.join(' ');
    return `nexus refuses \`${shown.length > 200 ? `${shown.slice(0, 200)}…` : shown}\`: ${why}. The rule: an AI never `
        + 'offers the person\'s own SSH keys (~/.ssh/id_* and any key under ~/.ssh not on nexus\'s allow list), so every '
        + 'ssh, scp, sftp, rsync over ssh and git over ssh names its config, its key and nothing else: '
        + `${kExample} (git: \`GIT_SSH_COMMAND="ssh -F /dev/null -i ~/.ssh/rowan-pq -o IdentitiesOnly=yes" git fetch `
        + 'git@host:org/repo.git` or `git -c core.sshCommand="…" …`, with the URL itself, not a ~/.ssh/config alias; '
        + 'rsync: `rsync -e "ssh -F /dev/null -i … -o IdentitiesOnly=yes" …`). No -A or ForwardAgent. '
        + `Keys allowed under ~/.ssh: ${allow.join(', ')} (~/${kSshAllowUnderHome}).`;
}

/** What the analysis knows of the line so far: shell variables (scalars split on blanks, arrays) and exports. */
interface Shell {
    here: string;
    vars: Map<string, string[]>;
    exported: Map<string, string>;
}

/** ssh's, scp's and sftp's options that take a value (OpenSSH 9/10). */
const kSshValued = new Set('BbcDEeFIiJLlmOoPpQRSWw');
const kScpValued = new Set('cDFiJloPSX');
const kSftpValued = new Set('BbcDFiJloPRSsX');

/** An ssh option word's key and value: `-o Key=value`, `-oKey=value`, `-o "Key value"`. */
function optionOf(text: string): [string, string] {
    const m = /^\s*([A-Za-z]+)\s*(?:=\s*|\s+)(.*)$/.exec(text);
    return m ? [(m[1] ?? '').toLowerCase(), (m[2] ?? '').trim()] : [text.toLowerCase(), ''];
}

/** Why a key file is not one an AI may offer, or undefined. */
function keyRefusal(raw: string, sh: Shell, home: string, allow: readonly string[], realpath: (p: string) => string):
    string | undefined {
    if (raw.replace(/^(\$HOME|\$\{HOME\})(?=\/|$)/, '').includes('$')) {
        return `its key ${raw} is a variable the command does not set, so which key it offers cannot be proven`;
    }
    const spelled = landing(raw, sh.here, home, (p) => p);
    const real = landing(raw, sh.here, home, realpath);
    for (const at of [spelled, real]) {
        if (posix.basename(at).startsWith('id_')) return `${raw} is one of the person's own keys (id_*)`;
    }
    const dirs = [posix.join(home, '.ssh')];
    try { dirs.push(posix.join(realpath(home), '.ssh')); } catch { /* not on disk */ }
    try { dirs.push(realpath(posix.join(home, '.ssh'))); } catch { /* not on disk */ }
    for (const at of [spelled, real]) {
        const dir = dirs.find((d) => at.startsWith(`${d}/`));
        if (dir === undefined) continue;
        const rel = at.slice(dir.length + 1).replace(/\.pub$/, '');
        const ok = allow.some((a) => new RegExp(`^${a.split('*').map((s) => s.replace(/[.+?^${}()|[\]\\]/g, '\\$&'))
            .join('[^/]*')}$`).test(rel));
        if (!ok) return `${raw} is a key under ~/.ssh that is not on the allow list`;
    }
    return undefined;
}

/**
 * Why one ssh, scp or sftp argv (words[0] the program) is refused, or undefined when it proves its key. `valued` are its
 * options that take a value; for ssh the first operand (the host) ends the options, the rest is the remote command.
 * `hostFollows`: the argv is a command git or rsync runs with the host appended (GIT_SSH_COMMAND, rsync -e).
 */
function sshArgvRefusal(words: readonly string[], sh: Shell, home: string, allow: readonly string[],
    realpath: (p: string) => string, hostFollows = false): string | undefined {
    const program = posix.basename(words[0] ?? '');
    const valued = program === 'scp' ? kScpValued : program === 'sftp' ? kSftpValued : kSshValued;
    const stopAtHost = program !== 'scp';
    const configs: string[] = [];
    const keys: string[] = [];
    let identitiesOnly: string | undefined;
    let noConnect = false;
    let host: string | undefined;
    for (let i = 1; i < words.length; i++) {
        const w = words[i] ?? '';
        if (w === '--') { host ??= words[i + 1]; break; }
        if (!w.startsWith('-') || w === '-') {
            if (stopAtHost) { host = w; break; }
            // scp: an operand with a colon before any slash is a remote one.
            if (/^[^/:]+:/.test(w)) host ??= w;
            continue;
        }
        for (let j = 1; j < w.length; j++) {
            const c = w.charAt(j);
            if (!valued.has(c)) {
                if (c === 'A') return 'it forwards the agent (-A): the agent holds the person\'s keys';
                // -G prints the configuration and -V the version: neither connects nor offers a key.
                if (program === 'ssh' && (c === 'G' || c === 'V')) noConnect = true;
                continue;
            }
            const value = j + 1 < w.length ? w.slice(j + 1) : words[++i];
            if (value === undefined) break;
            if (c === 'Q' && program === 'ssh') noConnect = true;
            if (c === 'F') configs.push(value);
            else if (c === 'i') keys.push(value);
            else if (c === 'J') return 'it jumps through another host (-J), whose ssh offers keys this command does not name';
            else if (c === 'S' && program !== 'ssh') {
                return `it runs ${value} in place of ssh (-S), whose keys cannot be proven`;
            } else if (c === 'o') {
                const [key, v] = optionOf(value);
                if (key === 'identityfile') keys.push(v);
                else if (key === 'identitiesonly') identitiesOnly ??= v.toLowerCase();
                else if (key === 'forwardagent' && !/^(no|false)$/i.test(v)) {
                    return `it forwards the agent (ForwardAgent ${v}): the agent holds the person's keys`;
                } else if (key === 'proxyjump') {
                    return 'it jumps through another host (ProxyJump), whose ssh offers keys this command does not name';
                } else if (key === 'proxycommand') {
                    const inner = lineRefusal(v, { ...sh, vars: new Map(sh.vars), exported: new Map(sh.exported) }, home,
                        allow, realpath);
                    if (inner !== undefined) return `its ProxyCommand: ${inner}`;
                }
            }
            break;
        }
    }
    // -G and -V print and exit; with no host (or, for scp, no remote operand) nothing connects.
    if (noConnect || (host === undefined && !hostFollows)) return undefined;
    if (configs.length === 0 || configs.some((f) => f !== '/dev/null')) {
        return configs.length === 0
            ? 'it reads ~/.ssh/config (no -F /dev/null), whose IdentityFile lines name the person\'s keys beside any -i'
            : `it reads the config file ${configs.find((f) => f !== '/dev/null') ?? ''}, not -F /dev/null`;
    }
    if (keys.length === 0) return 'it names no key (-i), so ssh offers its defaults, the person\'s ~/.ssh/id_*';
    for (const k of keys) {
        const why = keyRefusal(k, sh, home, allow, realpath);
        if (why !== undefined) return why;
    }
    if (identitiesOnly !== 'yes' && identitiesOnly !== 'true') {
        return 'it has no -o IdentitiesOnly=yes, so ssh offers the agent\'s keys and its defaults (~/.ssh/id_*) beside -i';
    }
    return undefined;
}

/** The index of ssh's host among its words (the first operand), or the last index when it has none. */
function hostIndex(words: readonly string[]): number {
    for (let i = 1; i < words.length; i++) {
        const w = words[i] ?? '';
        if (w === '--') return i + 1;
        if (!w.startsWith('-') || w === '-') return i;
        // An option that takes a value, given apart: its value is the next word.
        if (w.length === 2 && kSshValued.has(w.charAt(1))) i++;
    }
    return words.length - 1;
}

/** An ssh command given as text (GIT_SSH_COMMAND, core.sshCommand, rsync -e): refused unless it is a proving ssh. */
function sshTextRefusal(text: string, what: string, sh: Shell, home: string, allow: readonly string[],
    realpath: (p: string) => string): string | undefined {
    const { argv: words, unknown } = expand(simpleCommands(text)[0]?.words ?? [], sh);
    if (unknown.length > 0) return `its ${what} (${text}) names ${unknown.join(' ')}, which the command does not set`;
    if (posix.basename(words[0] ?? '') !== 'ssh') return `its ${what} (${text}) is not ssh, so its keys cannot be proven`;
    const why = sshArgvRefusal(words, sh, home, allow, realpath, true);
    return why === undefined ? undefined : `its ${what}: ${why}`;
}

/**
 * A word's variables expanded from what the line set. A whole word that is a variable the line does not set is kept as
 * written and named in `unknown`; HOME is kept for landing() to read; a part of a word is expanded where it is known.
 */
function expandWord(word: string, sh: Shell, unknown: string[]): string[] {
    const whole = /^\$(?:\{[=~]?([A-Za-z_][A-Za-z0-9_]*)(?:\[[@*]\])?\}|([A-Za-z_][A-Za-z0-9_]*))$/.exec(word);
    if (whole) {
        const name = whole[1] ?? whole[2] ?? '';
        if (name === 'HOME') return [word];
        const v = sh.vars.get(name) ?? (sh.exported.has(name)
            ? (sh.exported.get(name) ?? '').split(/\s+/).filter(Boolean) : undefined);
        if (v === undefined) { unknown.push(word); return [word]; }
        return v;
    }
    return [word.replace(/\$(?:\{([A-Za-z_][A-Za-z0-9_]*)\}|([A-Za-z_][A-Za-z0-9_]*))/g, (all, a?: string, b?: string) => {
        const name = a ?? b ?? '';
        if (name === 'HOME') return all;
        return sh.vars.get(name)?.join(' ') ?? sh.exported.get(name) ?? all;
    })];
}

function expand(words: readonly string[], sh: Shell): { argv: string[]; unknown: string[] } {
    const unknown: string[] = [];
    return { argv: words.flatMap((w) => expandWord(w, sh, unknown)), unknown };
}

/** The shell keywords and prefixes that run the next word. */
const kKeywords = new Set(['do', 'then', 'else', 'elif', 'if', 'while', 'until', '!', '{', '}', 'time']);
const kPrefixes = /^(sudo|env|nice|nohup|command|exec|time|xargs|caffeinate|stdbuf|ionice|chronic)$/;
/** Their options that take a separate value (nice -n 19, sudo -u nova, env -u VAR, xargs -I {}). */
const kPrefixValued = new Set(['-n', '-u', '-g', '-I', '-L', '-P', '-U', '-C', '-D', '-t', '-c', '-s']);

/** A simple command split into its environment assignments and its argv, past keywords and prefixes. */
function splitCommand(words: readonly string[]): { assigns: [string, string][]; argv: string[] } {
    const assigns: [string, string][] = [];
    let i = 0;
    while (i < words.length) {
        const w = words[i] ?? '';
        const a = /^([A-Za-z_][A-Za-z0-9_]*)=(.*)$/s.exec(w);
        if (a) { assigns.push([a[1] ?? '', a[2] ?? '']); i++; continue; }
        if (kKeywords.has(w)) { i++; continue; }
        const name = posix.basename(w);
        if (kPrefixes.test(name)) {
            i++;
            while (i < words.length && (words[i] ?? '').startsWith('-')) {
                if (kPrefixValued.has(words[i] ?? '')) i++;
                i++;
            }
            continue;
        }
        if (name === 'timeout' || name === 'gtimeout') {
            i++;
            while (i < words.length && (words[i] ?? '').startsWith('-')) i++;
            i++;
            continue;
        }
        break;
    }
    return { assigns, argv: words.slice(i) };
}

/** git's subcommands that reach a remote, and how the repository is found among their operands. */
const kGitNet = new Set(['push', 'fetch', 'pull', 'clone', 'ls-remote', 'fetch-pack', 'send-pack']);
/** git's global options that take a separate value. */
const kGitGlobalValued = new Set(['-C', '-c', '--git-dir', '--work-tree', '--namespace', '--exec-path', '--config-env']);
/** Options of the network subcommands that take a separate value: their value is not the repository. */
const kGitValued = new Set(['--depth', '-b', '--branch', '--origin', '-o', '--upload-pack', '-u', '--template',
    '--reference', '--reference-if-able', '--separate-git-dir', '-c', '--config', '--jobs', '-j', '--shallow-since',
    '--shallow-exclude', '--receive-pack', '--exec', '--push-option', '--server-option', '--negotiation-tip',
    '--recurse-submodules-default', '--filter', '--deepen', '--repo', '--bundle-uri']);

/** How git reaches a repository spelling: over ssh, plainly not, or a remote's name whose URL is not in the text. */
function gitTransport(repo: string | undefined): 'ssh' | 'local' | 'unknown' {
    if (repo === undefined) return 'unknown';
    if (/^(ssh|git\+ssh|ssh\+git):\/\//i.test(repo)) return 'ssh';
    if (/^(https?|file|git):\/\//i.test(repo)) return 'local';
    if (/^[a-z][a-z0-9+.-]*::/i.test(repo)) return 'local';   // a remote helper (nexusgit::, ext:: aside)
    if (/^(\/|\.\.?(\/|$)|~|\$HOME|\$\{HOME\})/.test(repo)) return 'local';
    // scp-like: a colon before any slash.
    const colon = repo.indexOf(':');
    const slash = repo.indexOf('/');
    if (colon > 0 && (slash < 0 || colon < slash)) return 'ssh';
    if (slash >= 0 || /\.(bundle|git)$/.test(repo)) return 'local';
    return 'unknown';
}

function gitRefusal(argv: readonly string[], env: ReadonlyMap<string, string>, sh: Shell, home: string,
    allow: readonly string[], realpath: (p: string) => string): string | undefined {
    let sshCommand: string | undefined;
    let i = 1;
    for (; i < argv.length; i++) {
        const w = argv[i] ?? '';
        if (!w.startsWith('-')) break;
        if (kGitGlobalValued.has(w)) {
            const v = argv[++i] ?? '';
            if (w === '-c' && /^core\.sshcommand=/i.test(v)) sshCommand = v.slice(v.indexOf('=') + 1);
            continue;
        }
    }
    const sub = argv[i] ?? '';
    const rest = argv.slice(i + 1);
    let net = kGitNet.has(sub);
    if (sub === 'archive') net = rest.some((w) => w.startsWith('--remote'));
    if (sub === 'remote') net = ['update', 'prune', 'show'].includes(rest[0] ?? '');
    if (sub === 'submodule') net = ['update', 'sync'].includes(rest.find((w) => !w.startsWith('-')) ?? '');
    if (!net) return undefined;
    const operands: string[] = [];
    for (let k = 0; k < rest.length; k++) {
        const w = rest[k] ?? '';
        if (w === '--') { operands.push(...rest.slice(k + 1)); break; }
        if (w.startsWith('-')) {
            if (kGitValued.has(w)) k++;
            const remote = /^--remote=(.*)$/.exec(w);
            if (remote) operands.unshift(remote[1] ?? '');
            continue;
        }
        operands.push(w);
    }
    // The repository is the first operand (the rest are refspecs, HEAD:refs/heads/main, or clone's directory).
    const transport = gitTransport(['remote', 'submodule'].includes(sub) ? undefined : operands[0]);
    if (transport === 'local') return undefined;
    const fromEnv = env.get('GIT_SSH_COMMAND');
    const command = fromEnv ?? sshCommand;
    const where = transport === 'ssh' ? 'it reaches its repository over ssh'
        : 'it reaches a remote by name, whose URL (and so ssh and ~/.ssh/config) the command does not show';
    if (command === undefined) {
        if (env.has('GIT_SSH')) return `${where}, through GIT_SSH ${env.get('GIT_SSH') ?? ''}, whose keys cannot be proven`;
        return `${where} with no GIT_SSH_COMMAND or core.sshCommand, so git's ssh offers ~/.ssh/config's keys and the `
            + 'person\'s ~/.ssh/id_*';
    }
    const why = sshTextRefusal(command, fromEnv !== undefined ? 'GIT_SSH_COMMAND' : 'core.sshCommand', sh, home, allow,
        realpath);
    return why === undefined ? undefined : `${where}, and ${why}`;
}

/** rsync's single-letter options that take a value. */
const kRsyncValued = new Set('efBTM@');

function rsyncRefusal(argv: readonly string[], env: ReadonlyMap<string, string>, sh: Shell, home: string,
    allow: readonly string[], realpath: (p: string) => string): string | undefined {
    let rsh: string | undefined;
    const operands: string[] = [];
    for (let i = 1; i < argv.length; i++) {
        const w = argv[i] ?? '';
        if (w === '--') { operands.push(...argv.slice(i + 1)); break; }
        if (w.startsWith('--')) {
            const m = /^--rsh(?:=(.*))?$/s.exec(w);
            if (m) rsh = m[1] ?? argv[++i];
            continue;
        }
        if (w.startsWith('-') && w !== '-') {
            for (let j = 1; j < w.length; j++) {
                const c = w.charAt(j);
                if (!kRsyncValued.has(c)) continue;
                const value = j + 1 < w.length ? w.slice(j + 1) : argv[++i];
                if (c === 'e') rsh = value;
                break;
            }
            continue;
        }
        operands.push(w);
    }
    // A remote over ssh: host:path, not host::module (the daemon) or rsync://.
    const remote = operands.some((o) => !/^rsync:\/\//i.test(o) && /^[^/:]+:(?!:)/.test(o));
    if (!remote) return undefined;
    const command = rsh ?? env.get('RSYNC_RSH');
    if (command === undefined) return 'it copies to or from a host over rsync\'s default ssh, with no -e naming its key';
    return sshTextRefusal(command, 'rsync -e', sh, home, allow, realpath);
}

/** The shells and eval: their command text is read as a line of its own. */
const kShells = /^(sh|bash|zsh|dash|ksh)$/;

/** Why a shell line is refused under the rule, or undefined. `sh` carries the line's variables and directory. */
function lineRefusal(line: string, sh: Shell, home: string, allow: readonly string[], realpath: (p: string) => string):
    string | undefined {
    // Arrays the line sets, as zsh and bash spell them: S=(ssh -F /dev/null ...).
    for (const m of line.matchAll(/(?:^|[\s;&|])([A-Za-z_][A-Za-z0-9_]*)=\(([^()]*)\)/g)) {
        sh.vars.set(m[1] ?? '', simpleCommands(m[2] ?? '')[0]?.words ?? []);
    }
    for (const { words } of simpleCommands(line)) {
        // A command substitution in backquotes, `ssh ...`, is a line of its own: the tokenizer keeps backquotes in its
        // words (and drops a here-document's body, whose backquotes are text).
        for (const inner of words.join(' ').matchAll(/`([^`]*)`/g)) {
            const why = lineRefusal(inner[1] ?? '', sh, home, allow, realpath);
            if (why !== undefined) return why;
        }
        // A command substitution inside a quoted word, "$(ssh ...)", is a line of its own.
        for (const w of words) {
            for (const inner of w.matchAll(/\$\((.*)\)/gs)) {
                const why = lineRefusal(inner[1] ?? '', sh, home, allow, realpath);
                if (why !== undefined) return why;
            }
        }
        const { assigns, argv: raw } = splitCommand(words);
        if (raw.length === 0) {
            for (const [k, v] of assigns) {
                if (v === '' && sh.vars.has(k)) continue;   // the array's own `S=(`, read above
                sh.vars.set(k, v.split(/\s+/).filter(Boolean));
                if (sh.exported.has(k)) sh.exported.set(k, v);
            }
            continue;
        }
        const name0 = posix.basename(raw[0] ?? '');
        if (words.some((w, k) => w === 'command' && /^-[vV]$/.test(words[k + 1] ?? ''))) continue;   // a lookup
        if (name0 === 'for' && raw[2] === 'in') {
            // A loop's variable: its first value stands for them all (hosts, branches).
            const first = expand(raw.slice(3, 4), sh).argv;
            sh.vars.set(raw[1] ?? '', first.length > 0 && !first.some((w) => w.includes('$')) ? first : ['value']);
            continue;
        }
        if (name0 === 'read') {
            for (const w of raw.slice(1).filter((x) => /^[A-Za-z_][A-Za-z0-9_]*$/.test(x))) sh.vars.set(w, ['value']);
            continue;
        }
        if (name0 === 'export') {
            for (const w of raw.slice(1)) {
                const a = /^([A-Za-z_][A-Za-z0-9_]*)=(.*)$/s.exec(w);
                if (a) { sh.exported.set(a[1] ?? '', a[2] ?? ''); sh.vars.set(a[1] ?? '', (a[2] ?? '').split(/\s+/).filter(Boolean)); }
            }
            continue;
        }
        if (name0 === 'unset') {
            for (const w of raw.slice(1)) { sh.exported.delete(w); sh.vars.delete(w); }
            continue;
        }
        if (name0 === 'cd' || name0 === 'pushd') {
            const target = raw.slice(1).find((w) => !w.startsWith('-'));
            sh.here = landing(target ?? '~', sh.here, home, realpath);
            continue;
        }
        const env = new Map(sh.exported);
        for (const [k, v] of assigns) env.set(k, v);
        if (kShells.test(name0)) {
            const c = raw.indexOf('-c');
            if (c >= 0 && raw[c + 1] !== undefined) {
                const why = lineRefusal(raw[c + 1] ?? '', { here: sh.here, vars: new Map(), exported: env }, home, allow,
                    realpath);
                if (why !== undefined) return why;
            }
            continue;
        }
        if (name0 === 'eval') {
            const why = lineRefusal(raw.slice(1).join(' '), sh, home, allow, realpath);
            if (why !== undefined) return why;
            continue;
        }
        const { argv, unknown } = expand(raw, sh);
        if (unknown.includes(raw[0] ?? '')) {
            // The program is a variable the line does not set: refused only when it reads as an ssh, by its name or by
            // a first operand that is a login at a host (user@host).
            if (/ssh|scp|sftp|rsync/i.test(raw[0] ?? '') || /^[^\s@/=-][^\s@/=]*@[A-Za-z0-9.[\]:_-]+$/.test(raw[1] ?? '')) {
                return refusal(raw, `its program ${raw[0] ?? ''} is a variable the command does not set, so its ssh `
                    + 'argv and the key it offers cannot be proven; spell the ssh out, or set the variable in the same '
                    + 'command', allow);
            }
            continue;
        }
        const name = posix.basename(argv[0] ?? '');
        let why: string | undefined;
        const blind = name === 'ssh' || name === 'autossh' ? unknown.filter((u) => raw.indexOf(u) <= hostIndex(raw)) : unknown;
        if (blind.length > 0 && /^(ssh|scp|sftp|autossh|rsync)$/.test(name)) {
            why = `its argument ${blind[0] ?? ''} is a variable the command does not set, which could carry another `
                + 'key, config or host, so the key it offers cannot be proven';
        } else if (name === 'ssh' || name === 'scp' || name === 'sftp' || name === 'autossh') {
            why = sshArgvRefusal(name === 'autossh' ? ['ssh', ...argv.slice(1)] : argv, sh, home, allow, realpath);
        } else if (name === 'rsync') {
            why = rsyncRefusal(argv, env, sh, home, allow, realpath);
        } else if (name === 'git') {
            why = gitRefusal(argv, env, sh, home, allow, realpath);
        }
        if (why !== undefined) return refusal(argv, why, allow);
    }
    return undefined;
}

/**
 * Why a shell command run in `cwd` is refused because an ssh in it could offer the person's own keys, or undefined.
 * `allow` is read only for a command that names ssh, scp, sftp, rsync or git, or has a variable (which may be one).
 */
export function sshIdentityRefusal(command: string, cwd: string, home: string, allow: () => readonly string[],
    realpath: (p: string) => string = (p) => p): string | undefined {
    if (!/ssh|scp|sftp|rsync|git|\$/i.test(command)) return undefined;
    const list = allow();
    return lineRefusal(command, { here: isAbsolute(cwd) ? cwd : home, vars: new Map(), exported: new Map() }, home,
        list, realpath);
}

/** The refusal for a tool call: a shell's command only, as the kill rule reads it (nexus-kill.ts). */
export function sshIdentityToolRefusal(tool: string, input: Record<string, unknown>, cwd: string, home: string,
    allow: () => readonly string[], realpath?: (p: string) => string): string | undefined {
    const command = input['command'];
    if (typeof command !== 'string' || !/^(Bash|Monitor)$|shell|exec/i.test(tool)) return undefined;
    return sshIdentityRefusal(command, cwd, home, allow, realpath);
}
