// The house tools (docs/house.md). nexus_source reads the source of the nexus build that is running the AI, served by
// this driver from the folder the server's `server` line names (`source`): the driver runs outside the AI's wall, so the
// wall needs no change, and the reading costs the server nothing. nexus_rough_edge and nexus_asked each write one
// `house` line to the server and wait for its `bus-result` (docs/driver-protocol.md, "The house"; Driver.houseSend).
//
// drivers/rpc/nexus_rpc/house_tool.py is the same for Codex, Grok, Muse and Antigravity, and both answer the shared
// cases of tests/driver/tool_cases.json ("source") word for word.

import {readFileSync, readdirSync, realpathSync, statSync, type Dirent} from 'node:fs';
import {isAbsolute, join, relative, sep} from 'node:path';
import {createContext, Script} from 'node:vm';
import {tool, type McpSdkServerConfigWithInstance} from '@anthropic-ai/claude-agent-sdk';
import {served} from './served.js';

export const kSourceTool = 'nexus_source';
export const kEdgeTool = 'nexus_rough_edge';
export const kAskedTool = 'nexus_asked';
export const kUiTool = 'nexus_ui';
export const kVersionTool = 'nexus_version';
export const kDiscordTool = 'nexus_discord';
const kUiVerbs = ['show', 'set', 'unset', 'undo', 'history', 'check', 'apply', 'promote'] as const;
const kUiKeyMax = 256;             // a setting's dotted key, bytes
const kUiValueMax = 16384;         // a setting's value, bytes
const kUiWhoMax = 256;             // who asked, bytes
const kDiscordActions = ['guilds', 'channels', 'read', 'send', 'reply', 'react'] as const;
const kDiscordForbidden = ['ai', 'account', 'credential', 'credentials', 'secret', 'token', 'bot', 'bot_token', 'discord', 'as', 'from'] as const;
export const kDiscordCrossAiRefusal = "Refused: nexus_discord uses only this AI's own server-held Discord bot credential; naming another AI or credential is not allowed.";
const kDiscordTextMax = 2000;
const kDiscordEmojiBytes = 128;
const kDiscordLimitMax = 50;
const kDiscordSnowflake = /^[0-9]{1,22}$/u;

const kStart = 'docs/the-code-that-runs-you.md';
const kReadDefault = 400;
const kReadMax = 2000;
const kOutputMax = 1 << 20;        // bytes of output, at most
const kGrepMatches = 200;
const kGrepLine = 300;             // characters of a matching line shown
const kGrepFileMax = 4 << 20;      // a larger file is skipped
const kDefaultGrepTimeoutMs = 2000;
const kCompileRegexScript = new Script('regex = new RegExp(pattern, "u");');
const kScanLinesScript = new Script(
    'hits = []; for (let i = 0; i < lines.length; i++) { if (regex.test(lines[i])) { hits.push(i); if (hits.length >= max) break; } }',
);
const kSniff = 8192;               // a NUL in this many first bytes: binary
const kStoryMax = 4096;            // did, happened, expected: bytes each
const kAnswerMax = 16384;          // good, comfortable, love: bytes each
const kRound = /^[0-9]{4}-[0-9]{2}-[0-9]{2}(-[0-9]+)?$/u;
const kOften = ['once', 'sometimes', 'often', 'always'] as const;

/** What the server line named for the house: the running build's source folder (with its build hash and version),
 * and whether it takes the `house` kind. */
export interface HouseServer { source?: string; build?: string; version?: string; house: boolean; ui?: boolean; versionTool?: boolean; discord?: boolean }

/** A `house` line's action and fields, before the driver adds its kind, turn and nonce. */
export interface HouseFields {
    action: 'edge' | 'edges' | 'asked' | 'answer' | 'ui' | 'version' | 'discord';
    did?: string; happened?: string; expected?: string; often?: string;
    round?: string; good?: string; comfortable?: string; love?: string;
    verb?: string; key?: string; value?: string; who?: string;     // nexus_ui (docs/ui-configuration.md), nexus_discord (verb)
    guild_id?: string; channel_id?: string; message_id?: string;
    text?: string; emoji?: string; limit?: number;
}

/** The driver's side of the house tools: what the server line named, a hook for when it arrives, and the line. */
export interface HouseBinding {
    server(): HouseServer;
    /** Called once the server line has been read: the tools it names are then offered. */
    watch(changed: () => void): void;
    call(fields: HouseFields): Promise<{receipt: string; error: string}>;
}

interface Answer {[key: string]: unknown; isError: boolean; content: {type: 'text'; text: string}[]}

function answer(text: string, failed = false): Answer {
    return {isError: failed, content: [{type: 'text', text}]};
}

/** One line saying why, to the AI. */
class Refused extends Error {}

// ---- nexus_source ----

/** [the real path, its path relative to the source] for `path`, or Refused: absolute, holding "..", leading outside
 * the source by a link, or not there. */
function resolve(root: string, path: string): [string, string] {
    if (isAbsolute(path) || path.startsWith('\\'))
        throw new Refused(`Refused: "${path}" is an absolute path; give a path relative to the repository root.`);
    if (path.split(/[/\\]/u).includes('..'))
        throw new Refused(`Refused: "${path}" holds ".."; give a path inside the source, relative to the repository root.`);
    let real: string;
    try {
        real = realpathSync(join(root, path));
    } catch {
        throw new Refused(`"${path}" is not in the source; list its directory to see what is.`);
    }
    if (real !== root && !real.startsWith(root + sep)) throw new Refused(`Refused: "${path}" leads outside the source.`);
    return [real, real === root ? '' : relative(root, real).split(sep).join('/')];
}

function binary(data: Buffer): boolean {
    return data.subarray(0, kSniff).includes(0);
}

/** The file's lines, without their ends (a final newline ends the last line; a CR before LF is dropped). */
function lines(data: Buffer): string[] {
    const all = data.toString('utf8').split('\n');
    if (all.at(-1) === '') all.pop();
    return all.map(line => line.endsWith('\r') ? line.slice(0, -1) : line);
}

function byName(a: Dirent, b: Dirent): number {
    return a.name < b.name ? -1 : a.name > b.name ? 1 : 0;
}

function about(root: string, server: HouseServer): string {
    let text: string;
    try {
        text = readFileSync(join(root, 'NEXUS-SOURCE'), 'utf8');
    } catch {
        throw new Refused('The source has no NEXUS-SOURCE file, so it cannot say which commit it was built from.');
    }
    const told = new Map<string, string>();
    for (const line of text.split('\n')) {
        const trimmed = line.trim();
        const at = trimmed.indexOf(' ');
        const key = at < 0 ? trimmed : trimmed.slice(0, at);
        if (['commit', 'changes', 'version', 'files'].includes(key) && !told.has(key))
            told.set(key, at < 0 ? '' : trimmed.slice(at + 1).trim());
    }
    return [
        `build: ${server.build ?? 'unknown'}`,
        `version: ${server.version ?? told.get('version') ?? 'unknown'}`,
        `commit: ${told.get('commit') ?? 'unknown'}`,
        `changes: ${told.get('changes') ?? 'unknown'}`,
        `files: ${told.get('files') ?? 'unknown'}`,
        `Start at ${kStart}`].join('\n');
}

function list(root: string, path: string): string {
    const [real, rel] = resolve(root, path);
    if (!statSync(real).isDirectory()) throw new Refused(`"${rel}" is a file; read it with action read.`);
    const out: string[] = [];
    let size = 0;
    for (const entry of readdirSync(real, {withFileTypes: true}).sort(byName)) {
        const name = entry.name + (entry.isDirectory() ? '/' : '');
        size += Buffer.byteLength(name) + 1;
        if (size > kOutputMax) {
            out.push('(cut at 1 MiB; list a directory below this one)');
            break;
        }
        out.push(name);
    }
    return out.length > 0 ? out.join('\n') : '(empty directory)';
}

function read(root: string, path: string, offset: number, limit: number): string {
    if (!path) throw new Refused('read needs a path to a file, relative to the repository root.');
    if (limit > kReadMax) throw new Refused(`limit is at most ${kReadMax} lines.`);
    const [real, rel] = resolve(root, path);
    if (statSync(real).isDirectory()) throw new Refused(`"${rel}" is a directory; list it with action list.`);
    const data = readFileSync(real);
    if (binary(data)) throw new Refused(`"${rel}" is binary; only text files are read.`);
    const all = lines(data);
    if (all.length === 0) return '(empty file)';
    if (offset > all.length) throw new Refused(`"${rel}" has ${all.length} lines; offset ${offset} is past its end.`);
    const out: string[] = [];
    let size = 0, last = offset - 1;
    for (let n = offset; n < Math.min(offset + limit, all.length + 1); n++) {
        const row = `${String(n).padStart(6)}\t${all[n - 1] ?? ''}`;
        size += Buffer.byteLength(row) + 1;
        if (size > kOutputMax - 100) break;
        out.push(row);
        last = n;
    }
    if (out.length === 0) throw new Refused(`Line ${offset} of "${rel}" is longer than 1 MiB; grep for what you need in it.`);
    if (last < all.length) out.push(`(lines ${offset}-${last} of ${all.length}; read on with offset ${last + 1})`);
    return out.join('\n');
}

/** Every regular file under real (itself, if a file), depth first in name order, never through a link. */
function* files(real: string, rel: string): Generator<[string, string]> {
    if (!statSync(real).isDirectory()) {
        yield [real, rel];
        return;
    }
    for (const entry of readdirSync(real, {withFileTypes: true}).sort(byName)) {
        const child = (rel ? rel + '/' : '') + entry.name;
        if (entry.isDirectory()) yield* files(join(real, entry.name), child);
        else if (entry.isFile()) yield [join(real, entry.name), child];
    }
}

interface GrepContext {
    pattern: string;
    regex: RegExp | null;
    lines: string[];
    hits: number[];
    max: number;
}

function errorMessage(e: unknown): string {
    if (typeof e === 'object' && e !== null && 'message' in e && typeof e.message === 'string') return e.message;
    return String(e);
}

function isVmTimeout(e: unknown): boolean {
    if (typeof e !== 'object' || e === null) return false;
    if ('code' in e && e.code === 'ERR_SCRIPT_EXECUTION_TIMEOUT') return true;
    return 'message' in e && typeof e.message === 'string' && e.message.includes('Script execution timed out');
}

function grep(root: string, pattern: string, path: string, timeoutMs = kDefaultGrepTimeoutMs): string {
    if (!pattern) throw new Refused('grep needs a pattern (a regular expression).');
    const rawCtx: GrepContext = {pattern, regex: null, lines: [], hits: [], max: 0};
    const vmCtx = createContext(rawCtx);
    try {
        kCompileRegexScript.runInContext(vmCtx, {timeout: Math.max(1, Math.min(timeoutMs, 200))});
    } catch (e) {
        if (isVmTimeout(e)) throw new Refused(`grep timed out after ${timeoutMs} ms; narrow the pattern or the path.`);
        throw new Refused(`The pattern is not a regular expression: ${errorMessage(e)}`);
    }
    const [real, rel] = resolve(root, path);
    const out: string[] = [];
    const deadline = Date.now() + Math.max(1, timeoutMs);
    let skipped = 0, more = false;
    for (const [file, name] of files(real, rel)) {
        let data: Buffer;
        try {
            if (statSync(file).size > kGrepFileMax) {
                skipped++;
                continue;
            }
            data = readFileSync(file);
        } catch {
            skipped++;
            continue;
        }
        if (binary(data)) {
            skipped++;
            continue;
        }
        const fileLines = lines(data);
        const remaining = deadline - Date.now();
        if (remaining <= 0) {
            throw new Refused(`grep timed out after ${timeoutMs} ms; narrow the pattern or the path.`);
        }
        rawCtx.lines = fileLines;
        rawCtx.max = kGrepMatches - out.length + 1;
        try {
            kScanLinesScript.runInContext(vmCtx, {timeout: remaining});
        } catch (e) {
            if (isVmTimeout(e)) {
                throw new Refused(`grep timed out after ${timeoutMs} ms; narrow the pattern or the path.`);
            }
            throw e;
        }
        for (const idx of rawCtx.hits) {
            if (out.length === kGrepMatches) {
                more = true;
                break;
            }
            out.push(`${name}:${idx + 1}: ${cut(fileLines[idx] ?? '', kGrepLine)}`);
        }
        if (more) {
            out.push(`(stopped at ${kGrepMatches} matches; narrow the pattern or the path)`);
            break;
        }
    }
    if (out.length === 0) out.push('No matches.');
    if (skipped > 0) out.push(`(${skipped} file${skipped === 1 ? '' : 's'} skipped: over 4 MiB, or binary)`);
    return out.join('\n');
}

/** `line`'s first `most` characters (code points, as Python counts them), and "…" when it was longer. */
function cut(line: string, most: number): string {
    let taken = 0, end = 0;
    for (const ch of line) {
        if (taken === most) return line.slice(0, end) + '…';
        taken++;
        end += ch.length;
    }
    return line;
}

/** An action as the AI wrote it, for a refusal. */
function shown(action: unknown): string {
    return typeof action === 'string' ? action : action === undefined ? '' : JSON.stringify(action);
}

function wholeNumber(v: unknown): v is number {
    return typeof v === 'number' && Number.isSafeInteger(v) && v >= 1;
}

/** One nexus_source call on the source folder the server named: its answer. */
export function sourceCall(server: HouseServer, args: Record<string, unknown>, grepTimeoutMs = kDefaultGrepTimeoutMs): Answer {
    try {
        if (server.source === undefined) throw new Refused('This nexus server names no source folder.');
        let root: string;
        try {
            root = realpathSync(server.source);
        } catch {
            throw new Refused('The source folder of the build serving you is gone; the server may have moved on to another build.');
        }
        const action = args['action'];
        const path = args['path'] ?? '';
        if (typeof path !== 'string') throw new Refused('path is text, relative to the repository root.');
        switch (action) {
            case 'about':
                return answer(about(root, server));
            case 'list':
                return answer(list(root, path));
            case 'read': {
                const offset = args['offset'] ?? 1, limit = args['limit'] ?? kReadDefault;
                if (!wholeNumber(offset) || !wholeNumber(limit)) throw new Refused('offset and limit are whole numbers from 1.');
                return answer(read(root, path, offset, limit));
            }
            case 'grep': {
                const pattern = args['pattern'] ?? '';
                if (typeof pattern !== 'string') throw new Refused('grep needs a pattern (a regular expression).');
                return answer(grep(root, pattern, path, grepTimeoutMs));
            }
            default:
                throw new Refused(`Unknown action "${shown(action)}": use about, list, read or grep.`);
        }
    } catch (e) {
        if (e instanceof Refused) return answer(e.message, true);
        const code = (e as NodeJS.ErrnoException).code;
        return answer(`The source could not be read: ${code ?? String(e)}.`, true);
    }
}

// ---- nexus_rough_edge and nexus_asked ----

function text(args: Record<string, unknown>, key: string, limit: number): string {
    const value = args[key];
    if (typeof value !== 'string') throw new Refused(`${key} is text.`);
    const size = Buffer.byteLength(value);
    if (size > limit) throw new Refused(`${key} is ${size} bytes; at most ${limit}.`);
    return value;
}

/** The `house` line's action and fields for one call of nexus_rough_edge or nexus_asked, or why it is refused: checked
 * here, so the AI is told at once and nothing is sent. */
export function houseFields(name: string, args: Record<string, unknown>): HouseFields | string {
    if (name === kUiTool) return uiFields(args);
    if (name === kDiscordTool) return discordFields(args);
    if (name === kVersionTool) {
        for (const key of Object.keys(args)) return `Unknown field "${key}".`;
        return {action: 'version'};
    }
    try {
        const known = name === kEdgeTool ? ['action', 'did', 'happened', 'expected', 'how_often']
            : ['action', 'round', 'good', 'comfortable', 'love'];
        for (const key of Object.keys(args)) if (!known.includes(key)) throw new Refused(`Unknown field "${key}".`);
        if (name === kEdgeTool) {
            const action = args['action'] ?? 'report';
            if (action === 'mine') return {action: 'edges'};
            if (action !== 'report') throw new Refused(`Unknown action "${shown(action)}": use report or mine.`);
            if (!['did', 'happened', 'expected'].every(k => k in args)) throw new Refused('A report needs did, happened and expected.');
            const fields: HouseFields = {action: 'edge', did: text(args, 'did', kStoryMax),
                happened: text(args, 'happened', kStoryMax), expected: text(args, 'expected', kStoryMax)};
            if ('how_often' in args) {
                const often = args['how_often'];
                if (typeof often !== 'string' || !(kOften as readonly string[]).includes(often))
                    throw new Refused('how_often is once, sometimes, often or always.');
                fields.often = often;
            }
            return fields;
        }
        const action = args['action'] ?? '';
        if (action === 'show') return {action: 'asked'};
        if (action !== 'answer') throw new Refused(`Unknown action "${shown(action)}": use show or answer.`);
        const round = args['round'];
        if (typeof round !== 'string' || !kRound.test(round))
            throw new Refused('round is the round\'s name, as show gives it (like 2026-12-01).');
        const fields: HouseFields = {action: 'answer', round};
        if ('good' in args) fields.good = text(args, 'good', kAnswerMax);
        if ('comfortable' in args) fields.comfortable = text(args, 'comfortable', kAnswerMax);
        if ('love' in args) fields.love = text(args, 'love', kAnswerMax);
        if (Object.keys(fields).length === 2) throw new Refused('An answer needs at least one of good, comfortable and love.');
        return fields;
    } catch (e) {
        if (e instanceof Refused) return e.message;
        throw e;
    }
}

/** The `house` line's fields for one nexus_ui call (action "ui"), or why it is refused: the shape checked here, the
 * setting itself by the window's own validator (docs/ui-configuration.md). */
export function uiFields(args: Record<string, unknown>): HouseFields | string {
    try {
        for (const key of Object.keys(args))
            if (!['action', 'key', 'value', 'who'].includes(key)) throw new Refused(`Unknown field "${key}".`);
        const verb = args['action'];
        if (typeof verb !== 'string' || !(kUiVerbs as readonly string[]).includes(verb))
            throw new Refused(`Unknown action "${shown(verb ?? '')}": use show, set, unset, undo, history, check, apply or promote.`);
        const fields: HouseFields = {action: 'ui', verb};
        if ('key' in args) fields.key = text(args, 'key', kUiKeyMax);
        if ('value' in args) fields.value = text(args, 'value', kUiValueMax);
        if ('who' in args) fields.who = text(args, 'who', kUiWhoMax);
        if (verb === 'promote') {
            if ('key' in args || 'value' in args) throw new Refused('promote takes no key or value.');
            if (!fields.who?.trim()) throw new Refused('promote needs who asked for the change.');
        }
        if (verb === 'check' || verb === 'apply') {
            if ('key' in args) throw new Refused(`${verb} takes no key.`);
            if (!fields.value?.trim()) throw new Refused(`${verb} needs the client config as JSON text in value.`);
            if (verb === 'apply' && !fields.who?.trim()) throw new Refused('apply needs who asked for the change.');
        }
        return fields;
    } catch (e) {
        if (e instanceof Refused) return e.message;
        throw e;
    }
}

function snowflake(args: Record<string, unknown>, key: string, verb: string): string {
    const val = args[key];
    if (typeof val === 'string' && val.includes('DISCORD_')) throw new Refused(kDiscordCrossAiRefusal);
    if (typeof val !== 'string' || !kDiscordSnowflake.test(val))
        throw new Refused(`${verb} requires ${key} as a Discord snowflake (1 to 22 digits).`);
    return val;
}

function discordText(args: Record<string, unknown>): string {
    const val = args['text'];
    if (typeof val !== 'string' || !val.isWellFormed())
        throw new Refused('text must be valid UTF-8, 1 to 2000 characters.');
    let chars = 0;
    for (let i = 0; i < val.length; ) {
        const cp = val.codePointAt(i) ?? 0;
        i += cp > 0xffff ? 2 : 1;
        chars++;
    }
    if (chars < 1 || chars > kDiscordTextMax)
        throw new Refused('text must be valid UTF-8, 1 to 2000 characters.');
    return val;
}

function discordEmoji(args: Record<string, unknown>): string {
    const val = args['emoji'];
    if (typeof val !== 'string' || val.length === 0 || !val.isWellFormed() ||
        Buffer.byteLength(val, 'utf8') > kDiscordEmojiBytes || val.includes('..')) {
        throw new Refused('emoji must be valid UTF-8, 1 to 128 bytes, without whitespace or path separators.');
    }
    for (const ch of val) {
        const cp = ch.codePointAt(0) ?? 0;
        if (cp <= 0x20 || cp === 0x7f || '/?#\\'.includes(ch))
            throw new Refused('emoji must be valid UTF-8, 1 to 128 bytes, without whitespace or path separators.');
    }
    return val;
}

/** The `house` line's fields for one nexus_discord call (action "discord"), or why it is refused before anything is sent. */
export function discordFields(args: Record<string, unknown>): HouseFields | string {
    try {
        for (const key of Object.keys(args)) {
            if ((kDiscordForbidden as readonly string[]).includes(key)) throw new Refused(kDiscordCrossAiRefusal);
        }
        const known = ['action', 'guild_id', 'channel_id', 'message_id', 'text', 'emoji', 'limit'];
        for (const key of Object.keys(args)) {
            if (!known.includes(key)) throw new Refused(`Unknown field "${key}".`);
        }
        for (const key of ['guild_id', 'channel_id', 'message_id']) {
            const val = args[key];
            if (typeof val === 'string' && val.includes('DISCORD_')) throw new Refused(kDiscordCrossAiRefusal);
        }
        const verb = args['action'];
        if (typeof verb !== 'string' || !(kDiscordActions as readonly string[]).includes(verb))
            throw new Refused(`Unknown action "${shown(verb ?? '')}": use guilds, channels, read, send, reply or react.`);
        const fields: HouseFields = {action: 'discord', verb};
        if (verb === 'guilds') {
            if (Object.keys(args).length > 1) throw new Refused('guilds takes only action.');
            return fields;
        }
        if (verb === 'channels') {
            if (Object.keys(args).some(k => k !== 'action' && k !== 'guild_id'))
                throw new Refused('channels takes only action and guild_id.');
            fields.guild_id = snowflake(args, 'guild_id', verb);
            return fields;
        }
        fields.channel_id = snowflake(args, 'channel_id', verb);
        if (verb === 'read') {
            if (Object.keys(args).some(k => k !== 'action' && k !== 'channel_id' && k !== 'limit'))
                throw new Refused('read takes only action, channel_id, and optional limit.');
            if ('limit' in args) {
                const lim = args['limit'];
                if (typeof lim !== 'number' || !Number.isInteger(lim) || lim < 1 || lim > kDiscordLimitMax)
                    throw new Refused('limit must be 1 to 50.');
                fields.limit = lim;
            }
            return fields;
        }
        if (verb === 'send') {
            if (Object.keys(args).some(k => k !== 'action' && k !== 'channel_id' && k !== 'text'))
                throw new Refused('send takes only action, channel_id, and text.');
            fields.text = discordText(args);
            return fields;
        }
        fields.message_id = snowflake(args, 'message_id', verb);
        if (verb === 'reply') {
            if (Object.keys(args).some(k => k !== 'action' && k !== 'channel_id' && k !== 'message_id' && k !== 'text'))
                throw new Refused('reply takes only action, channel_id, message_id, and text.');
            fields.text = discordText(args);
            return fields;
        }
        if (Object.keys(args).some(k => k !== 'action' && k !== 'channel_id' && k !== 'message_id' && k !== 'emoji'))
            throw new Refused('react takes only action, channel_id, message_id, and emoji.');
        fields.emoji = discordEmoji(args);
        return fields;
    } catch (e) {
        if (e instanceof Refused) return e.message;
        throw e;
    }
}

/** The house tools, nexus_ui, nexus_version and nexus_discord, offered only once the server line names each (offerHouse). */
export function houseTools(binding: HouseBinding) {
    const send = async (name: string, args: Record<string, unknown>): Promise<Answer> => {
        const fields = houseFields(name, args);
        if (typeof fields === 'string') return answer(fields, true);
        const {receipt, error} = await binding.call(fields);
        return answer(error || receipt, Boolean(error));
    };
    // Each tool's description and schema are tools.json's (served.ts), as for every nexus tool.
    return [
        tool(...served('nexus_source'), args => Promise.resolve(sourceCall(binding.server(), args))),
        tool(...served('nexus_rough_edge'), args => send(kEdgeTool, args)),
        tool(...served('nexus_asked'), args => send(kAskedTool, args)),
        tool(...served('nexus_ui'), args => send(kUiTool, args)),
        tool(...served('nexus_version'), args => send(kVersionTool, args)),
        tool(...served('nexus_discord'), args => send(kDiscordTool, args)),
    ];
}

interface Registered { enabled: boolean; enable(): void; disable(): void }

/** Offers each house tool on `mcp` only while the server line names it: nexus_source with a `source`, the other two
 * with the feature "house". The harness starts before the server line is read, so the tools are registered disabled
 * and enabled when it arrives; the MCP server then tells Claude its tool list changed (tools/list_changed). */
export function offerHouse(mcp: McpSdkServerConfigWithInstance, binding: HouseBinding): void {
    // The SDK keeps each registered tool's handle (enable, disable) only in its McpServer's map; the SDK is pinned.
    const registered = (mcp.instance as unknown as {_registeredTools: Partial<Record<string, Registered>>})._registeredTools;
    const handles = [kSourceTool, kEdgeTool, kAskedTool, kUiTool, kVersionTool, kDiscordTool].map(name => {
        const handle = registered[name];
        if (!handle) throw new Error(`The MCP server did not register ${name}`);
        return handle;
    });
    const update = (): void => {
        const server = binding.server();
        const want = [server.source !== undefined, server.house, server.house, server.ui === true,
            server.versionTool === true, server.discord === true];
        handles.forEach((handle, i) => {
            if (handle.enabled !== want[i]) {
                if (want[i]) handle.enable();
                else handle.disable();
            }
        });
    };
    update();
    binding.watch(update);
}
