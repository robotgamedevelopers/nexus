// The root rule (src/roots.ts) against the shared corpus, tests/wall/root-commands.txt, which the RPC drivers'
// project_shell and nexus_sandbox answer too: every case answered, by spelling alone (no path is looked up on disk).
// The hook end to end (a refused Bash, Glob and Read; the admin's hook with no sandbox) follows.

import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { test } from 'node:test';

import { kRootRuleText, rootRefusal, rootToolRefusal, simpleCommands } from '../../src/roots.js';
import { kSystemReads, rootHooks } from '../../src/wall.js';

const kHome = '/home/person';
const kAI = `${kHome}/NexusWorkspaces/ai`;
const noDisk = (): string => { throw new Error('ENOENT'); };

interface Case { verdict: string; cwd: string; command: string; line: number }

function corpus(): Case[] {
    const text = readFileSync(new URL('../../../../../tests/wall/root-commands.txt', import.meta.url), 'utf8');
    const out: Case[] = [];
    text.split('\n').forEach((row, i) => {
        if (row === '' || row.startsWith('#')) return;
        const a = row.indexOf('\t');
        const b = row.indexOf('\t', a + 1);
        assert.ok(a > 0 && b > a, `row ${i + 1} is not <verdict>\\t<cwd>\\t<command>`);
        out.push({ verdict: row.slice(0, a), cwd: row.slice(a + 1, b), command: row.slice(b + 1), line: i + 1 });
    });
    return out;
}

function cwdOf(c: string): string {
    return c === 'AI' ? kAI : c === 'SUB' ? `${kAI}/work/bench` : c;
}

void test('every case of the shared corpus is answered as it says', () => {
    const cases = corpus();
    assert.ok(cases.length >= 60, 'the corpus is read whole');
    for (const c of cases) {
        assert.ok(c.verdict === 'refuse' || c.verdict === 'allow', `line ${c.line}: verdict ${c.verdict}`);
        const why = rootRefusal(c.command, cwdOf(c.cwd), kAI, kHome, noDisk);
        if (c.verdict === 'refuse') {
            assert.ok(why !== undefined, `line ${c.line} must be refused: ${c.command}`);
            assert.ok(why.startsWith(kRootRuleText), `line ${c.line}: the refusal names the rule`);
        } else {
            assert.equal(why, undefined, `line ${c.line} must be allowed: ${c.command}`);
        }
    }
});

void test('the firmlink and links are resolved before deciding', () => {
    const links = (p: string): string => {
        if (p === `${kAI}/up`) return '/';
        if (p === `${kAI}/data`) return '/System/Volumes/Data/home/person';
        throw new Error('ENOENT');
    };
    assert.notEqual(rootRefusal('ls up', kAI, kAI, kHome, links), undefined);
    assert.notEqual(rootRefusal('find data -name x', kAI, kAI, kHome, links), undefined);
    assert.equal(rootRefusal('ls src', kAI, kAI, kHome, links), undefined);
});

void test('a here-document body is data, and quotes keep a word whole', () => {
    assert.deepEqual(simpleCommands("cat <<'EOF' > f\nfind / -name x\nEOF\nls").map((s) => s.words),
        [['cat', '>', 'f'], ['ls']]);
    assert.deepEqual(simpleCommands('echo "a / b" && ls /tmp').map((s) => s.words), [['echo', 'a / b'], ['ls', '/tmp']]);
});

void test('the file tools: a search of / or ~ is refused, a file in the AI\'s directory is not', () => {
    assert.notEqual(rootToolRefusal('Glob', { pattern: '/**/tla2tools.jar' }, kAI, kAI, kHome, noDisk), undefined);
    assert.notEqual(rootToolRefusal('Glob', { pattern: '**/*.jar', path: '/' }, kAI, kAI, kHome, noDisk), undefined);
    assert.notEqual(rootToolRefusal('Grep', { pattern: 'x', path: '~' }, kAI, kAI, kHome, noDisk), undefined);
    assert.notEqual(rootToolRefusal('Bash', { command: 'find / -name x' }, kAI, kAI, kHome, noDisk), undefined);
    assert.equal(rootToolRefusal('Grep', { pattern: '/Users', path: '.' }, kAI, kAI, kHome, noDisk), undefined);
    assert.equal(rootToolRefusal('Read', { file_path: `${kAI}/notes.md` }, kAI, kAI, kHome, noDisk), undefined);
    assert.equal(rootToolRefusal('Read', { file_path: '/etc/hosts' }, kAI, kAI, kHome, noDisk), undefined);
});

void test('the hook refuses with the rule\'s words, for an AI with no sandbox too', async () => {
    const hooks = rootHooks(kAI, kHome, noDisk);
    const hook = hooks.PreToolUse?.[0]?.hooks[0];
    assert.ok(hook !== undefined);
    const ask = async (command: string): Promise<unknown> => hook({
        hook_event_name: 'PreToolUse', tool_name: 'Bash', tool_input: { command }, cwd: kAI, session_id: 's',
        transcript_path: '', tool_use_id: 't',
    } as never, 't', { signal: new AbortController().signal });
    const refused = await ask('find / -name tla2tools.jar -maxdepth 5') as { hookSpecificOutput?: Partial<Record<string, string>> };
    const out = refused.hookSpecificOutput ?? {};
    assert.equal(out['permissionDecision'], 'deny');
    const reason = String(out['permissionDecisionReason']);
    assert.ok(reason.startsWith(kRootRuleText));
    assert.deepEqual(await ask('ls'), {});
});

void test('the sandbox\'s system reads are the model\'s allow-list, entry for entry (models/ProcessWall.tla)', () => {
    const text = readFileSync(new URL('../../../../../models/MCProcessWall.tla', import.meta.url), 'utf8');
    const at = text.indexOf('MCSystemRoots == {');
    assert.ok(at >= 0);
    const body = text.slice(at + 'MCSystemRoots == {'.length, text.indexOf('}', at));
    const model = body.split(',').map((s) => s.trim().replace(/^"|"$/g, '')).filter((s) => s !== '').sort();
    // The links macOS keeps in / are read as themselves (a link is not a root): the rest is the model's list.
    const links = ['/etc', '/var', '/var/db/xcode_select_link', '/private/var/db/xcode_select_link'];
    const code = (kSystemReads['darwin'] ?? []).filter((r) => !links.includes(r)).sort();
    assert.deepEqual(code, model);
    for (const r of kSystemReads['darwin'] ?? []) {
        assert.ok(!['/', '/System', '/Library', '/Users', '/Volumes', '/Applications', '/System/Volumes/Data'].includes(r), r);
    }
});

void test('hardened bypasses are refused (comment heredoc, quote desync, wrappers, grep flags, tilde/param/brace, NUL)', () => {
    const bypasses: Array<[string, string]> = [
        ['commented_heredoc', '# <<EOF\nfind / -name secret'],
        ['escaped_dquote_desync', 'echo "\\""; find /'],
        ['env_mdfind', 'env mdfind foo'],
        ['env_prefix_mdfind', 'FOO=1 mdfind foo'],
        ['command_mdfind', 'command mdfind foo'],
        ['exec_mdfind', 'exec mdfind foo'],
        ['backtick_ls_root', 'echo `ls /`'],
        ['nested_sh_c', "sh -c 'find /'"],
        ['nested_bash_e_c', "bash -e -c 'find /'"],
        ['grep_attached_f', 'grep -rn -f/dev/null /'],
        ['rg_long_regexp', 'rg --regexp=secret /Users'],
        ['grep_attached_e', 'grep -efoo /'],
        ['tilde_user', 'ls ~glenn'],
        ['param_home_trim', 'ls ${HOME%/}'],
        ['brace_expansion', 'ls /{Users,Library}'],
        ['nul_byte', 'ls /\0'],
    ];
    for (const [name, cmd] of bypasses) {
        const why = rootRefusal(cmd, kAI, kAI, kHome, noDisk);
        assert.ok(why !== undefined, `${name} (${cmd}) must be refused`);
    }
});
