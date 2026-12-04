// How every nexus_* tool's answer is given (drivers/rpc/nexus_rpc/result_cap.py is its twin for the RPC drivers; both
// hold the same limits and the same words, and each driver's unit tests pin them; docs/policy.md, "A tool answer too
// large for one turn").
//
// An answer up to the answer limit is given whole. A larger one is given as its head, then one note: the full size, the
// path of a file in the AI's own work dir holding the whole of it, how to read it, and how to ask the tool for less.
// The file is in the work dir because every harness's wall reads it (the AI's TMPDIR is not inside Codex's wall); the
// wall is never widened for it. The folder (kSpillPrefix) holds a .gitignore of "*", so git never shows it; a driver
// keeps its newest `keep` files, and the server's housekeeping removes a quiet folder (docs/housekeeping.md). A file
// that cannot be written is said in the note, and the answer is then cut at the answer limit as before: never silently.
//
// Why 64 KiB: Claude Code writes an MCP result larger than its limit (MAX_MCP_OUTPUT_TOKENS, 25,000 tokens by default)
// to a file of its own, outside the AI's wall, and gives the AI only the file's name. 64 KiB of the text these tools
// return (English, JSON, tables; about 3 to 4 bytes a token) is about 16,000 to 22,000 tokens: under that limit with
// room for the note. The limits are the server policy's (server_limits tool_*), given to the driver as
// NEXUS_TOOL_ANSWER.

import { randomBytes } from 'node:crypto';
import { closeSync, mkdirSync, openSync, realpathSync, unlinkSync, writeFileSync, writeSync } from 'node:fs';
import { isAbsolute, join } from 'node:path';
import type { SdkMcpToolDefinition } from '@anthropic-ai/claude-agent-sdk';

/** The largest answer given whole, in UTF-8 bytes of text (server_limits tool_answer_bytes's default). */
export const kToolResultCap = 64 * 1024;

export interface AnswerLimits { answer: number; head: number; file: number; keep: number }
/** The defaults of every limit: the server's (src/policy/limits.h ServerLimits), used when NEXUS_TOOL_ANSWER is absent. */
export const kDefaultLimits: Readonly<AnswerLimits> = {
    answer: 64 * 1024, head: 8 * 1024, file: 64 * 1024 * 1024, keep: 32,
};
export const kToolAnswerVariable = 'NEXUS_TOOL_ANSWER';
/** The folder in the work dir that holds a driver's spilled answers (housekeeping.h kSpillPrefix). */
export const kSpillPrefix = '.nexus-spill-';

/** How to get less from a tool whose help shows narrowing arguments, by tool; others get kGeneralHint. */
export const kNarrowingHints: Readonly<Record<string, string>> = {
    nexus_sprint: 'Name one record: action show with args [<name>]; for the queue, action queue with args ["--state", <state>] '
        + 'or ["--json"] (nova-sprint help show, help queue).',
    nexus_registry: 'Read one record: args [<kind>, "show", <name>]; history takes --max <n> (nova-config help).',
    nexus_config: 'Read one record: action "<kind> show" with name; history takes limit and since.',
};
export const kGeneralHint = 'Ask for less: name one record, or use the verb\'s own filter or paging arguments (its help '
    + 'lists them).';

const say = (line: string): void => { process.stderr.write(`${line}\n`); };

/** The limits in `value` ("answer=<bytes>,head=<bytes>,file=<bytes>,keep=<count>", as the server writes it), or the
 * defaults when it is absent. A value this cannot read is said (to `tell`) and the defaults used. */
export function limitsFrom(value: string | undefined, tell: (line: string) => void = say): AnswerLimits {
    if (value === undefined || value === '') return { ...kDefaultLimits };
    const out: AnswerLimits = { ...kDefaultLimits };
    for (const item of value.split(',')) {
        const [key, number] = item.split('=', 2) as [string, string | undefined];
        if (!(key in out) || number === undefined || !/^[0-9]+$/.test(number) || Number(number) < 1) {
            tell(`nexus-claude-driver: ${kToolAnswerVariable}='${value}' cannot be read (${item}); the default tool answer `
                + 'limits are used');
            return { ...kDefaultLimits };
        }
        out[key as keyof AnswerLimits] = Number(number);
    }
    if (out.head > out.answer) {
        tell(`nexus-claude-driver: ${kToolAnswerVariable}='${value}' cannot be read (head is more than answer); the `
            + 'default tool answer limits are used');
        return { ...kDefaultLimits };
    }
    return out;
}

const hint = (tool: string): string => kNarrowingHints[tool] ?? kGeneralHint;

/** The note that ends the head of an answer whose whole is in the file at `path` (its first `fileBytes`). */
export function spilledNotice(tool: string, fullBytes: number, shownBytes: number, path: string, fileBytes: number): string {
    const cut = fullBytes > fileBytes ? ` (its first ${fileBytes} bytes: the file holds no more)` : '';
    return `\n\n[Output too large for one answer: ${fullBytes} bytes, of which the first ${shownBytes} are above. `
        + `The whole output is in ${path}${cut}. Read it with your file-reading tool, or in your shell with `
        + `sed -n '1,200p' '${path}' or grep. ${hint(tool)}]`;
}

/** The note that ends an answer cut at `answer` bytes because its whole could not be kept in a file: `why`. */
export function truncationNotice(tool: string, fullBytes: number, why: string, answer: number = kToolResultCap): string {
    return `\n\n[Output too large for one answer: ${fullBytes} bytes; only its start is shown, ${answer} bytes with `
        + `this note. The whole output could not be kept in a file for you: ${why}. ${hint(tool)}]`;
}

/** The longest prefix of `text` that is at most `bytes` UTF-8 bytes, cut between characters, never inside one. */
export function utf8Prefix(text: string, bytes: number): string {
    const buf = Buffer.from(text, 'utf8');
    if (buf.length <= bytes) return text;
    let cut = Math.max(0, bytes);
    while (cut > 0 && ((buf[cut] ?? 0) & 0xc0) === 0x80) cut--;   // buf[cut] is a continuation: back to its lead byte
    return buf.subarray(0, cut).toString('utf8');
}

const size = (t: string): number => Buffer.byteLength(t, 'utf8');
const errorText = (e: unknown): string => {
    const err = e as NodeJS.ErrnoException;
    return err.code !== undefined ? `${err.code}: ${err.message}` : e instanceof Error ? e.message : String(e);
};

/** A driver's folder of whole answers, made in `workDir` at the first one. `suffix` names the folder (random). */
export class Spill {
    folder: string | undefined;
    count = 0;
    readonly files: string[] = [];
    constructor(readonly workDir: string, readonly limits: AnswerLimits = { ...kDefaultLimits },
        private readonly suffix: () => string = () => randomBytes(6).toString('hex'),
        private readonly tell: (line: string) => void = say) {}

    private make(): string {
        const folder = join(this.workDir, kSpillPrefix + this.suffix());
        mkdirSync(folder, { mode: 0o700 });
        writeFileSync(join(folder, '.gitignore'), '*\n');   // git never shows the folder, the .gitignore included
        this.folder = folder;
        return folder;
    }

    /** The path of a new file holding `text` (its first `file` bytes); throws with why when it cannot be written. */
    write(tool: string, text: string): string {
        if (this.workDir === '' || !isAbsolute(this.workDir)) throw new Error('this driver has no work dir to keep it in');
        const data = Buffer.from(utf8Prefix(text, this.limits.file), 'utf8');
        this.count += 1;
        const name = `${this.count}-${tool.replace(/[^A-Za-z0-9_.-]/g, '_').slice(0, 64)}.txt`;
        let path: string;
        for (let attempt = 0; ; attempt++) {
            path = join(this.folder ?? this.make(), name);
            let fd: number;
            try {
                fd = openSync(path, 'wx', 0o600);
            } catch (e) {
                if ((e as NodeJS.ErrnoException).code !== 'ENOENT' || attempt > 0) throw e;
                this.folder = undefined;       // housekeeping took a quiet folder: a new one
                this.files.length = 0;
                continue;
            }
            try {
                writeSync(fd, data);
            } finally {
                closeSync(fd);
            }
            break;
        }
        this.files.push(path);
        for (let old = this.files.length > this.limits.keep ? this.files.shift() : undefined; old !== undefined;
            old = this.files.length > this.limits.keep ? this.files.shift() : undefined) {
            try {
                unlinkSync(old);
            } catch (e) {
                if ((e as NodeJS.ErrnoException).code !== 'ENOENT') {
                    this.tell(`nexus-claude-driver: an old spilled tool answer ${old} could not be removed: ${errorText(e)}; `
                        + 'housekeeping removes its folder once it is quiet');
                }
            }
        }
        return path;
    }
}

/** The Spill of a driver working in `cwd` (as the file system resolves it), with the limits the server gave it. */
export function spillFor(cwd: string, env: NodeJS.ProcessEnv = process.env): Spill {
    let dir = cwd;
    try {
        dir = realpathSync(cwd);
    } catch {
        // kept as given: a write there says what is wrong
    }
    return new Spill(dir, limitsFrom(env[kToolAnswerVariable]));
}

// What a tool handler answers (the MCP CallToolResult, as the SDK types it).
type ToolResult = Awaited<ReturnType<SdkMcpToolDefinition['handler']>>;
type Content = ToolResult['content'][number];

/** How many bytes of text a head cut at `room` holds (capResult's walk, counted). */
function shown(content: ToolResult['content'], room: number): number {
    let n = 0;
    for (const c of content) {
        if (c.type !== 'text') continue;
        if (size(c.text) <= room) {
            n += size(c.text);
            room -= size(c.text);
        } else {
            return n + size(utf8Prefix(c.text, room));
        }
    }
    return n;
}

/** `result` as the AI is given it: unchanged when its text fits the answer limit; otherwise its head and the note
 * that names the file holding the whole (`spill`), or, when that cannot be written, the text cut at the answer limit
 * and a note that says why. Non-text parts are kept. */
export function capResult(tool: string, result: ToolResult, spill?: Spill): ToolResult {
    const limits = spill?.limits ?? kDefaultLimits;
    const full = result.content.reduce((n, c) => n + (c.type === 'text' ? size(c.text) : 0), 0);
    if (full <= limits.answer) return result;
    let notice: string;
    let room: number;
    try {
        if (spill === undefined) throw new Error('this driver has no work dir to keep it in');
        const path = spill.write(tool, result.content.flatMap((c) => c.type === 'text' ? [c.text] : []).join('\n'));
        room = Math.max(0, Math.min(limits.head, limits.answer - size(spilledNotice(tool, full, 0, path, limits.file)) - 16));
        notice = spilledNotice(tool, full, shown(result.content, room), path, limits.file);
    } catch (e) {
        notice = truncationNotice(tool, full, errorText(e), limits.answer);
        room = limits.answer - size(notice);
    }
    let noticed = false;
    const content: Content[] = [];
    for (const c of result.content) {
        if (c.type !== 'text') {
            content.push(c);
            continue;
        }
        if (noticed) continue;
        if (size(c.text) <= room) {
            content.push(c);
            room -= size(c.text);
            continue;
        }
        content.push({...c, text: utf8Prefix(c.text, room) + notice});
        noticed = true;
    }
    return {...result, content};
}

/** A tool definition whose handler's result goes through capResult, spilling to `spill()`'s folder. */
// eslint-disable-next-line @typescript-eslint/no-explicit-any -- the SDK's own tools list is SdkMcpToolDefinition<any>
export function capped<S extends SdkMcpToolDefinition<any>>(def: S, spill: () => Spill | undefined = () => undefined): S {
    const handler = def.handler;
    return {...def, handler: async (args: Parameters<S['handler']>[0], extra: unknown) => capResult(def.name, await handler(args, extra), spill())};
}
