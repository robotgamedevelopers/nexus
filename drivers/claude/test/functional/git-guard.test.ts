// The git guard (bin/git-guard/git, wall.ts kGitGuardDir) end to end with real git: no git runs inside a submodule.
// The canary is a repository with a submodule whose .gitmodules entry says `ignore = none`, whose git directory sits
// behind a gitfile in a folder of another name, and whose config names a clean filter (for `*`, by the submodule's own
// .gitattributes) that makes a marker file. Plain git status runs that filter (the red control, run last on the same
// fixture so it is shown armed); the same commands through the guard do not. The guard's refusals and its rewriting of
// the command line are shown with a stand-in git that prints what it was given. A functional test (real processes):
// `npm run test:functional`, never in the unit tests. Everything is in the test's own temporary directory, with git's
// global and system config off.

import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import { appendFileSync, chmodSync, existsSync, mkdirSync, mkdtempSync, renameSync, rmSync, symlinkSync, utimesSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { after, test } from 'node:test';

import { gitGuardPath, guardedGitEnv, isExecutableFile, kGitGuardDir, pinnedGit } from '../../src/wall.js';

const realGit = pinnedGit(process.platform, isExecutableFile);
const guard = join(kGitGuardDir, 'git');
const root = mkdtempSync(join(tmpdir(), 'nexus-git-guard-'));
after(() => { rmSync(root, { recursive: true, force: true }); });

const home = join(root, 'home');
mkdirSync(home);
const baseEnv: Record<string, string> = {
    PATH: '/usr/bin:/bin', HOME: home, GIT_CONFIG_NOSYSTEM: '1', GIT_CONFIG_GLOBAL: '/dev/null', LC_ALL: 'C',
};

function run(program: string, args: readonly string[], cwd: string, env: Record<string, string> = baseEnv) {
    const r = spawnSync(program, args, { cwd, env, encoding: 'utf8' });
    return { status: r.status, out: r.stdout, err: r.stderr };
}

/** The canary in a new folder of `root`: the AI's repository and the marker its submodule's filter would make. */
function canary(name: string): { repo: string; marker: string } {
    const git = realGit ?? 'git';
    const dir = join(root, name);
    mkdirSync(dir);
    const marker = join(dir, 'FILTER-RAN');
    const G = ['-c', 'user.name=t', '-c', 'user.email=t@t', '-c', 'init.defaultBranch=main', '-c', 'protocol.file.allow=always'];
    const must = (args: readonly string[], cwd: string): void => {
        const r = run(git, [...G, ...args], cwd);
        assert.equal(r.status, 0, `git ${args.join(' ')}: ${r.err}`);
    };
    const sub = join(dir, 'subsrc');
    mkdirSync(sub);
    must(['init', '-q'], sub);
    writeFileSync(join(sub, 's'), 's\n');
    must(['add', 's'], sub);
    must(['commit', '-qm', 's'], sub);
    const repo = join(dir, 'ai');
    mkdirSync(repo);
    must(['init', '-q'], repo);
    writeFileSync(join(repo, 'a'), 'a\n');
    must(['add', 'a'], repo);
    must(['commit', '-qm', 'a'], repo);
    must(['clone', '-q', '../subsrc', 'sub'], repo);
    must(['add', 'sub'], repo);
    // The submodule's git directory behind a gitfile, in a folder not named .git, with a filter in its config.
    const hidden = join(dir, 'innocuous-dir');
    renameSync(join(repo, 'sub/.git'), hidden);
    writeFileSync(join(repo, 'sub/.git'), `gitdir: ${hidden}\n`);
    appendFileSync(join(hidden, 'config'), `[filter "x"]\n\tclean = touch ${marker}; cat\n`);
    writeFileSync(join(repo, 'sub/.gitattributes'), '* filter=x\n');
    writeFileSync(join(repo, '.gitmodules'), '[submodule "sub"]\n\tpath = sub\n\turl = ../subsrc\n\tignore = none\n');
    must(['add', '.gitmodules'], repo);
    must(['commit', '-qm', 'm'], repo);
    // A file in the submodule changed, with a time its index does not hold: git hashes it, through the filter.
    writeFileSync(join(repo, 'sub/s'), 't\n');
    const later = new Date(Date.now() + 10_000);
    utimesSync(join(repo, 'sub/s'), later, later);
    assert.ok(!existsSync(marker), 'the filter has not run while the canary was made');
    return { repo, marker };
}

const kNoGit = realGit === undefined;

void test('plain git status runs the submodule\'s filter; status and diff through the guard never do', { skip: kNoGit }, () => {
    const { repo, marker } = canary('canary');
    const env = guardedGitEnv(baseEnv, realGit);
    // Claude's own session-start status, as it gives it (with the hardening the driver adds in the environment).
    const claude = ['-c', 'submodule.recurse=false', '-c', 'core.hooksPath=/dev/null', '-c', 'color.status=false',
        '--no-optional-locks', 'status', '--short', '--ignore-submodules=dirty'];
    const hardened = { ...env, GIT_CONFIG_COUNT: '2', GIT_CONFIG_KEY_0: 'core.fsmonitor', GIT_CONFIG_VALUE_0: 'false',
        GIT_CONFIG_KEY_1: 'diff.ignoreSubmodules', GIT_CONFIG_VALUE_1: 'dirty' };
    const commands: { args: string[]; env?: Record<string, string> }[] = [
        { args: ['status', '--porcelain'] },
        { args: ['status', '--porcelain', '--untracked-files=normal'], env: hardened },
        { args: ['status', '--porcelain', '--ignore-submodules=none'] },
        { args: ['status', '--ignore-sub=none'] },
        { args: claude, env: hardened },
        { args: ['diff'] },
        { args: ['diff', '--stat', '--ignore-submodules=untracked'] },
        { args: ['diff-index', 'HEAD'] },
        { args: ['diff-files'] },
        { args: ['-C', repo, '-c', 'diff.ignoreSubmodules=none', 'diff', '--quiet'] },
        { args: ['status', '--ignore-=none'] },
        { args: ['-c', 'submodule.sub.ignore=none', 'status', '--porcelain'] },
    ];
    for (const c of commands) {
        const r = run(guard, c.args, repo, c.env ?? env);
        assert.ok(r.status === 0 || r.status === 1, `${c.args.join(' ')}: ${String(r.status)} ${r.err}`);
        assert.ok(!existsSync(marker), `the guard's ${c.args.join(' ')} ran the submodule's filter`);
    }
    // The red control, on the same fixture: the fixture is armed, and plain git runs the filter.
    const r = run(realGit ?? 'git', ['status', '--porcelain'], repo);
    assert.equal(r.status, 0, r.err);
    assert.ok(existsSync(marker), 'plain git status ran the submodule\'s filter (the canary is armed)');
});

// The commands that look inside a submodule whatever the command line says: each, plain, runs the filter (red), and
// through the guard does not: the per-name submodule.<name>.ignore=all and diff.ignoreSubmodules=all it gives, and
// for git add the submodule's path left out of the pathspec.
void test('stash, describe --dirty, commit -a and add through the guard never run the submodule\'s filter', { skip: kNoGit }, () => {
    const env = guardedGitEnv(baseEnv, realGit);
    const who = ['-c', 'user.name=t', '-c', 'user.email=t@t'];
    const commands: string[][] = [
        ['stash'], ['describe', '--dirty', '--always'], [...who, 'commit', '-qam', 'c'], [...who, 'commit', '--dry-run', '-a'],
        ['add', '-A'], ['add', '-u'], ['add', '.'], ['add', 'sub'], ['add', '--', 'sub'],
    ];
    for (const args of commands) {
        const label = args.filter((a) => !who.includes(a)).join(' ');
        const plain = canary(`red-${label.replace(/[^a-z]/g, '-')}`);
        run(realGit ?? 'git', args, plain.repo);
        assert.ok(existsSync(plain.marker), `plain git ${label} ran the submodule's filter (red)`);
        const guarded = canary(`green-${label.replace(/[^a-z]/g, '-')}`);
        const r = run(guard, args, guarded.repo, env);
        assert.ok(!existsSync(guarded.marker), `the guard's git ${label} ran the submodule's filter: ${r.err}`);
    }
    // git add still adds everything else, from the top of the tree and from a folder in it.
    const { repo, marker } = canary('add-works');
    mkdirSync(join(repo, 'd'));
    writeFileSync(join(repo, 'd/q'), 'q\n');
    writeFileSync(join(repo, 'a'), 'changed\n');
    const r = run(guard, ['add', '-A'], join(repo, 'd'), env);
    assert.equal(r.status, 0, r.err);
    assert.match(r.err, /leaves out the submodule path\(s\) sub/);
    const staged = run(realGit ?? 'git', ['diff', '--cached', '--name-only', '--ignore-submodules=all'], repo);
    assert.deepEqual(staged.out.trim().split('\n'), ['a', 'd/q']);
    assert.ok(!existsSync(marker));
});

void test('plain git diff runs the filter too (the red control for diff)', { skip: kNoGit }, () => {
    const { repo, marker } = canary('canary-diff');
    run(realGit ?? 'git', ['diff', '--stat'], repo);
    assert.ok(existsSync(marker), 'plain git diff ran the submodule\'s filter');
});

void test('a submodule moved to another commit: the guard runs nothing there, and its diff does not show the move', { skip: kNoGit }, () => {
    const { repo, marker } = canary('moved');
    const sub = join(repo, 'sub');
    const git = realGit ?? 'git';
    // Committed inside the submodule with its filter off (-c filter.x.clean=cat), so the move is the only change.
    assert.equal(run(git, ['-c', 'filter.x.clean=cat', 'checkout', '-q', '--', 's'], sub).status, 0);
    writeFileSync(join(sub, 'n'), 'n\n');
    assert.equal(run(git, ['-c', 'filter.x.clean=cat', 'add', 'n'], sub).status, 0);
    assert.equal(run(git, ['-c', 'filter.x.clean=cat', '-c', 'user.name=t', '-c', 'user.email=t@t', 'commit', '-qm', 'n'], sub).status, 0);
    rmSync(marker, { force: true });
    const r = run(guard, ['diff', '--quiet', 'HEAD'], repo, guardedGitEnv(baseEnv, realGit));
    assert.ok(!existsSync(marker), 'the guard ran the submodule\'s filter');
    // --ignore-submodules=all hides it from status and diff alike: what the guard trades for running nothing there.
    assert.equal(r.status, 0, 'diff through the guard sees no submodule change');
});

/** A stand-in for git that prints each argument on its own line. */
const fake = join(root, 'fake-git');
// It answers no repository (rev-parse fails), so the guard finds no submodules to name.
writeFileSync(fake, '#!/bin/sh\ncase " $* " in *" rev-parse "*) exit 1 ;; esac\nfor a in "$@"; do printf "%s\\n" "$a"; done\n');
chmodSync(fake, 0o755);
const fakeEnv = guardedGitEnv(baseEnv, fake);

function through(args: readonly string[], env: Record<string, string> = fakeEnv) {
    const r = run(guard, args, root, env);
    return { ...r, args: r.out === '' ? [] : r.out.replace(/\n$/, '').split('\n') };
}

void test('the guard puts --ignore-submodules=all on status and diff, in place of any other, and runs the pinned git', () => {
    const d = ['-c', 'core.fsmonitor=false', '-c', 'core.sshCommand=ssh', '-c', 'core.pager=cat', '-c', 'core.editor=:',
        '-c', 'sequence.editor=:', '-c', 'core.askPass=', '-c', 'core.hooksPath=/dev/null', '-c', 'credential.helper=',
        '-c', 'diff.ignoreSubmodules=all'];
    const ign = '--ignore-submodules=all';
    const cases: [string[], string[]][] = [
        [['status', '--short'], [...d, 'status', '--short', ign]],
        [['-C', '/x', '-c', 'a=b', 'status', '--ignore-submodules=dirty', '--', '--ignore-submodules=none'],
            ['-C', '/x', '-c', 'a=b', ...d, 'status', ign, '--', '--ignore-submodules=none']],
        [['diff', '--ignore-sub=none', 'HEAD'], [...d, 'diff', 'HEAD', ign]],
        [['status', '--ignore-=none'], [...d, 'status', ign]],
        [['status', '--ig=none', '--ignore=none', '--no-ig'], [...d, 'status', ign]],
        [['status', '--ignored', '--end-of-options', 'x'], [...d, 'status', '--ignored', ign, '--end-of-options', 'x']],
        [['diff', '--no-ignore-submodules', '--ignore-submodules'], [...d, 'diff', ign]],
        [['diff', '--no-index', '--ignore-space-change', 'a', 'b'], [...d, 'diff', '--no-index', '--ignore-space-change', 'a', 'b', ign]],
        [['diff-index', 'HEAD'], [...d, 'diff-index', 'HEAD', ign]],
        [['diff-files'], [...d, 'diff-files', ign]],
        [['--no-optional-locks', 'status'], ['--no-optional-locks', ...d, 'status', ign]],
        [['log', '--oneline', '--ignore-submodules=none'], [...d, 'log', '--oneline', '--ignore-submodules=none']],
        [['commit', '-m', '--recurse-submodules is a phrase'], [...d, 'commit', '-m', '--recurse-submodules is a phrase']],
        [['fetch', '--no-recurse-submodules'], [...d, 'fetch', '--no-recurse-submodules']],
        [['fetch', '--recurse-submodules=no'], [...d, 'fetch', '--recurse-submodules=no']],
        [['-c', 'submodule.recurse=false', 'status'], ['-c', 'submodule.recurse=false', ...d, 'status', ign]],
        [['grep', '--recursive', 'x'], [...d, 'grep', '--recursive', 'x']],
        [['--version'], ['--version']],
    ];
    for (const [given, want] of cases) {
        const r = through(given);
        assert.equal(r.status, 0, `${given.join(' ')}: ${r.err}`);
        assert.deepEqual(r.args, ['-c', 'submodule.recurse=false', ...want], given.join(' '));
    }
    const allowedEnv = through(['status'], { ...fakeEnv, GIT_CONFIG_PARAMETERS: "'submodule.recurse'='false' 'a.b'='c'" });
    assert.equal(allowedEnv.status, 0, allowedEnv.err);
});

void test('the guard refuses git submodule, --recurse-submodules and submodule.recurse set true', () => {
    const refused: { args: string[]; env?: Record<string, string> }[] = [
        { args: ['submodule', 'update', '--init'] },
        { args: ['-C', '/x', 'submodule'] },
        { args: ['clone', '--recurse-submodules', 'u', 'd'] },
        { args: ['clone', '--recursive', 'u', 'd'] },
        { args: ['clone', '--recurs', 'u', 'd'] },
        { args: ['fetch', '--recurse-submodules=on-demand'] },
        { args: ['pull', '--recurse-sub'] },
        { args: ['checkout', '--recurse-submodules', 'main'] },
        { args: ['ls-files', '--recurse-submodules'] },
        { args: ['-c', 'submodule.recurse=true', 'checkout', 'main'] },
        { args: ['-c', 'SubModule.Recurse', 'status'] },
        { args: ['--config-env=submodule.recurse=WANT', 'pull'], env: { ...fakeEnv, WANT: 'yes' } },
        { args: ['--config-env', 'submodule.recurse=WANT', 'pull'], env: { ...fakeEnv, WANT: 'on' } },
        { args: ['pull'], env: { ...fakeEnv, GIT_CONFIG_COUNT: '1', GIT_CONFIG_KEY_0: 'submodule.recurse', GIT_CONFIG_VALUE_0: 'true' } },
        { args: ['pull'], env: { ...fakeEnv, GIT_CONFIG_PARAMETERS: "'a.b'='c' 'submodule.recurse'='true'" } },
        { args: ['pull'], env: { ...fakeEnv, GIT_CONFIG_PARAMETERS: "'submodule.recurse=1'" } },
        { args: ['pull'], env: { ...fakeEnv, GIT_CONFIG_PARAMETERS: "'submodule.recurse'" } },
    ];
    for (const c of refused) {
        const r = through(c.args, c.env);
        assert.equal(r.status, 128, `${c.args.join(' ')} was not refused: ${r.out}`);
        assert.equal(r.out, '', `${c.args.join(' ')} reached git`);
        assert.match(r.err, /^nexus git guard: .*(submodule|recurse)/, c.args.join(' '));
    }
});

void test('with no pinned git the guard refuses every git, and never looks on PATH', () => {
    const env: Record<string, string> = { ...guardedGitEnv(baseEnv, undefined), PATH: `${kGitGuardDir}:${root}` };
    const r = run(guard, ['status'], root, env);
    assert.equal(r.status, 128);
    assert.match(r.err, /no pinned git/);
    const relative = run(guard, ['status'], root, { ...baseEnv, NEXUS_REAL_GIT: 'git' });
    assert.equal(relative.status, 128);
    assert.match(relative.err, /no pinned git/);
});

// git looks up `git-<command>` and short-named credential helpers across the whole PATH. A folder the AI writes, last
// on the caller's PATH, holds a planted git-st and git-credential-x; the person's own config names helper `x`.
// Plain git with that PATH runs both (the red control: the same with or without the guard before this change); the
// guard runs git with the PATH the driver computed (gitGuardPath, which leaves that folder out), and neither runs.
void test('the guard runs git with a PATH of what the AI cannot write: no planted git-<command> or credential helper', { skip: kNoGit }, () => {
    const dir = join(root, 'planted');
    const aiBin = join(dir, 'ai-bin');
    mkdirSync(aiBin, { recursive: true });
    const ran = (name: string): string => join(dir, `RAN-${name}`);
    for (const name of ['git-st', 'git-credential-x']) {
        writeFileSync(join(aiBin, name), `#!/bin/sh\ntouch '${ran(name)}'\n`);
        chmodSync(join(aiBin, name), 0o755);
    }
    const hostConfig = join(dir, 'host-gitconfig');
    writeFileSync(hostConfig, '[credential]\n\thelper = x\n');
    const callerPath = `/usr/bin:/bin:${aiBin}`;
    const asked = 'protocol=https\nhost=example.invalid\n\n';
    const tryBoth = (program: string, env: Record<string, string>): string[] => {
        rmSync(ran('git-st'), { force: true });
        rmSync(ran('git-credential-x'), { force: true });
        spawnSync(program, ['st'], { cwd: dir, env, encoding: 'utf8' });
        spawnSync(program, ['credential', 'fill'], { cwd: dir, env, input: asked, encoding: 'utf8' });
        return ['git-st', 'git-credential-x'].filter((n) => existsSync(ran(n)));
    };
    const plain = { ...baseEnv, PATH: callerPath, GIT_CONFIG_GLOBAL: hostConfig, GIT_TERMINAL_PROMPT: '0' };
    // Red: plain git (as Claude's harness ran it before the guard) runs both planted programs.
    assert.deepEqual(tryBoth(realGit ?? 'git', plain), ['git-st', 'git-credential-x']);
    // Red: the guard handed a PATH that holds the AI's folder (as #2013 first did, passing the caller's on) runs the
    // planted git-st (the credential helper is cleared by the guard's credential.helper= whatever the PATH).
    assert.deepEqual(tryBoth(guard, { ...guardedGitEnv(plain, realGit, `${kGitGuardDir}:${callerPath}`) }), ['git-st']);
    // Green: the driver's PATH for git leaves the AI's folder out, whatever the caller's PATH holds.
    const gitPath = gitGuardPath(callerPath, [dir]);
    assert.equal(gitPath, `${kGitGuardDir}:/usr/bin:/bin`);
    assert.deepEqual(tryBoth(guard, guardedGitEnv(plain, realGit, gitPath)), []);
    // Empty and relative entries (the working directory, where a planted git-st sits too) are dropped by the guard.
    writeFileSync(join(dir, 'git-st'), `#!/bin/sh\ntouch '${ran('git-st')}'\n`);
    chmodSync(join(dir, 'git-st'), 0o755);
    assert.deepEqual(tryBoth(guard, guardedGitEnv(plain, realGit, `:.:ai-bin:${kGitGuardDir}:/usr/bin:/bin`)), []);
});

// A PATH folder the wall denies, inside a folder the AI writes (a virtualenv's bin in its checkout): the AI renames the
// parent and puts a new folder at the same path, with a planted git-st in it. The PATH the driver computes for git
// leaves out every folder inside one the AI writes, denied or not, so git never looks there.
void test('a denied PATH folder whose parent the AI can rename is not on git\'s PATH: no git-st planted through it', { skip: kNoGit }, () => {
    const dir = join(root, 'renamed-parent');
    const venvBin = join(dir, 'proj/.venv/bin');
    const kept = join(dir, 'held/bin');
    mkdirSync(venvBin, { recursive: true });
    mkdirSync(kept, { recursive: true });
    const marker = join(dir, 'RAN-git-st');
    const callerPath = `/usr/bin:/bin:${venvBin}:${kept}`;
    // At the driver's start: the AI writes `dir` (the wall's denies inside it keep nothing on git's PATH).
    const gitPath = gitGuardPath(callerPath, [dir]);
    assert.equal(gitPath, `${kGitGuardDir}:/usr/bin:/bin`);
    // The AI, later: the parent renamed aside, a new .venv/bin at the old path, with git-st in it.
    renameSync(join(dir, 'proj/.venv'), join(dir, 'proj/.venv-aside'));
    mkdirSync(venvBin, { recursive: true });
    writeFileSync(join(venvBin, 'git-st'), `#!/bin/sh\ntouch '${marker}'\n`);
    chmodSync(join(venvBin, 'git-st'), 0o755);
    const plain = { ...baseEnv, PATH: callerPath };
    spawnSync(realGit ?? 'git', ['st'], { cwd: dir, env: plain });
    assert.ok(existsSync(marker), 'plain git runs the git-st planted through the renamed parent (red)');
    rmSync(marker, { force: true });
    spawnSync(guard, ['st'], { cwd: dir, env: guardedGitEnv(plain, realGit, gitPath) });
    assert.ok(!existsSync(marker), 'the guard ran the git-st planted through the renamed parent');
});

/** A repository in a new folder of `root`, with one commit: its path. */
function plainRepo(name: string): string {
    const repo = join(root, name, 'repo');
    mkdirSync(repo, { recursive: true });
    const git = realGit ?? 'git';
    const G = ['-c', 'user.name=t', '-c', 'user.email=t@t', '-c', 'init.defaultBranch=main'];
    for (const args of [['init', '-q'], ['add', '.'], ['commit', '-qm', 'a']]) {
        if (args[0] === 'add') writeFileSync(join(repo, 'a'), 'a\n');
        const r = run(git, [...G, ...args], repo);
        assert.equal(r.status, 0, r.err);
    }
    return repo;
}

// The AI moves its checkout's .git aside (the sandbox lets it rename the parent of what it denies) and puts in its
// place a gitfile or a link to a git directory of its own making, whose config names a filter: a config the deny on
// .git/config never reaches. Or it makes a new .git directory whose config (where the sandbox lets it write one)
// names a program. Plain git runs each (red); through the guard, git refuses the repository or runs none of them.
void test('a .git swapped for a gitfile, a link or a new config: the guard runs none of the AI\'s programs', { skip: kNoGit }, () => {
    const env = guardedGitEnv(baseEnv, realGit);
    const git = realGit ?? 'git';
    const armed = (name: string, how: 'gitfile' | 'symlink' | 'newdir' | 'include'): { repo: string; marker: string } => {
        const repo = plainRepo(name);
        const marker = join(root, name, 'RAN');
        const theirs = join(root, name, 'innocuous');
        renameSync(join(repo, '.git'), join(root, name, 'aside'));
        if (how === 'newdir' || how === 'include') {
            renameSync(join(root, name, 'aside'), join(repo, '.git'));
        } else {
            renameSync(join(root, name, 'aside'), theirs);
            if (how === 'gitfile') writeFileSync(join(repo, '.git'), `gitdir: ${theirs}\n`);
            else symlinkSync(theirs, join(repo, '.git'));
        }
        const filter = `[filter "x"]\n\tclean = touch ${marker}; cat\n`;
        if (how === 'include') {
            writeFileSync(join(root, name, 'extra.cfg'), filter);
            appendFileSync(join(repo, '.git/config'), `[include]\n\tpath = ${join(root, name, 'extra.cfg')}\n`);
        } else {
            appendFileSync(how === 'newdir' ? join(repo, '.git/config') : join(theirs, 'config'), filter);
        }
        writeFileSync(join(repo, '.gitattributes'), '* filter=x\n');
        writeFileSync(join(repo, 'a'), 'b\n');
        return { repo, marker };
    };
    for (const how of ['gitfile', 'symlink', 'newdir', 'include'] as const) {
        const red = armed(`swap-red-${how}`, how);
        run(git, ['status', '--porcelain'], red.repo);
        assert.ok(existsSync(red.marker), `plain git status ran the filter through a ${how} .git (red)`);
        const green = armed(`swap-green-${how}`, how);
        const r = run(guard, ['status', '--porcelain'], green.repo, env);
        assert.equal(r.status, 128, `${how}: ${r.out}`);
        assert.match(r.err, /^nexus git guard: /, how);
        assert.ok(!existsSync(green.marker), `the guard ran the filter through a ${how} .git`);
    }
});

// core.fsmonitor and core.sshCommand in the repository's own config name programs git runs: the guard's command line
// overrides them. Plain git runs each (red); through the guard, neither runs and git still works.
void test('core.fsmonitor and core.sshCommand from the repository\'s config never run through the guard', { skip: kNoGit }, () => {
    const env = guardedGitEnv(baseEnv, realGit);
    const git = realGit ?? 'git';
    const setUp = (name: string): { repo: string; marker: string } => {
        const repo = plainRepo(name);
        const marker = join(root, name, 'RAN');
        const program = join(root, name, 'program');
        writeFileSync(program, `#!/bin/sh\ntouch '${marker}'\nexit 1\n`);
        chmodSync(program, 0o755);
        appendFileSync(join(repo, '.git/config'), `[core]\n\tfsmonitor = ${program}\n\tsshCommand = ${program}\n`);
        return { repo, marker };
    };
    for (const args of [['status', '--porcelain'], ['ls-remote', 'ssh://example.invalid/x.git']]) {
        const red = setUp(`over-red-${args[0] ?? ''}`);
        run(git, args, red.repo, { ...baseEnv, GIT_SSH_VARIANT: 'ssh' });
        assert.ok(existsSync(red.marker), `plain git ${args.join(' ')} ran the repository's program (red)`);
        const green = setUp(`over-green-${args[0] ?? ''}`);
        run(guard, args, green.repo, env);
        assert.ok(!existsSync(green.marker), `the guard's git ${args.join(' ')} ran the repository's program`);
    }
    const ok = setUp('over-works');
    assert.equal(run(guard, ['status', '--porcelain'], ok.repo, env).status, 0);
});

// A linked worktree's .git is a gitfile: allowed when it names <repository>/.git/worktrees/<name> of a repository of
// the person's own, so an AI's worktrees keep working; a credential helper in the repository's config is refused.
void test('a linked worktree works through the guard; a repository credential helper is refused', { skip: kNoGit }, () => {
    const env = guardedGitEnv(baseEnv, realGit);
    const repo = plainRepo('worktree');
    const wt = join(root, 'worktree', 'wt');
    assert.equal(run(realGit ?? 'git', ['worktree', 'add', '-q', wt], repo).status, 0);
    const r = run(guard, ['status', '--porcelain'], wt, env);
    assert.equal(r.status, 0, r.err);
    appendFileSync(join(repo, '.git/config'), '[credential]\n\thelper = !touch /nonexistent/never\n');
    const refused = run(guard, ['credential', 'fill'], repo, env);
    assert.equal(refused.status, 128);
    assert.match(refused.err, /credential\.helper/);
});
