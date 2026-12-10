// Claude Code's own name for the session the driver runs (AGENTS.md "Sessions"; docs/driver-protocol.md `name`;
// models/HarnessName.tla). Claude Code keeps it in the session's transcript, <config>/projects/<the working directory
// with every character but A-Z, a-z and 0-9 made "-">/<session id>.jsonl, as lines of their own: one of type ai-title
// (aiTitle) when it names the session itself, from the first prompt, and one of type custom-title (customTitle) for a
// /rename; each is written again later (on every resume), and the last of each kind holds. A custom title wins over
// Claude's own (the Agent SDK's SDKSessionInfo, "custom title, auto-generated summary"). The stream the SDK gives the
// driver carries neither (Claude Code 2.1.322, test/fixtures), so the driver reads the file.
//
// The reader keeps its place: the byte after the last whole line it read, so each check reads only what Claude added
// since, and a line Claude has not finished writing is left for the next check. It forgets everything of a session
// when the harness moves to another (a new session file). The name goes to the server only when it differs from the
// last one this process said, and never empty: a session with no title says nothing.

/** What the reader reads the files with: the real ones in main.ts, bytes in memory in the tests and the walk. */
export interface TitleFiles {
    /** At most `max` bytes of the file at `path` from byte `from`; fewer at its end; undefined when it is not there. */
    read(path: string, from: number, max: number): Uint8Array | undefined;
    /** The names in the directory `dir`; none when it is not there. */
    list(dir: string): string[];
}

/** The reader's state, as models/HarnessName.tla names it (the walk's trace). */
export interface TitleState {
    session: string;
    off: number;            // bytes of the session's file read, each up to a line's end
    custom: string;         // the last custom-title read ('' none)
    ai: string;             // the last ai-title read ('' none)
    said: string;           // the last name written ('' none)
}

/** One read's most, so a long transcript is read in pieces. */
export const kTitleChunk = 1 << 20;

const kNewline = 0x0a;

/** The folder Claude keeps a project's transcripts in, under its state directory (wall.ts projectStateOf). */
export function projectFolder(cwd: string): string {
    return cwd.replace(/[^A-Za-z0-9]/g, '-');
}

export class SessionTitle {
    protected session = '';
    protected path: string | undefined;
    protected off = 0;
    protected custom = '';
    protected ai = '';
    protected said = '';

    /** `projects`: the account's <config>/projects; `cwd`: the directory Claude runs in. */
    constructor(private readonly files: TitleFiles, private readonly projects: string, private readonly cwd: string,
                private readonly chunk: number = kTitleChunk) {}

    /** The harness's session is `id` (the driver's session line): a new one is read from its start. */
    learn(id: string): void {
        if (id === this.session) {
            return;
        }
        this.session = id;
        this.forget();
    }

    /** Reads what Claude added to the session's file; the name to write, when it changed, else undefined. */
    check(): string | undefined {
        if (this.session === '') {
            return undefined;
        }
        const path = this.locate();
        if (path === undefined) {
            return undefined;
        }
        let rest: Uint8Array = new Uint8Array(0);
        for (;;) {
            const piece = this.files.read(path, this.off + rest.length, this.chunk);
            if (piece === undefined) {
                break;
            }
            const data = rest.length === 0 ? piece : concat(rest, piece);
            const used = this.lines(data);
            this.off += used;
            rest = data.subarray(used);
            if (piece.length < this.chunk) {
                break;
            }
        }
        const name = this.title();
        if (name === '' || name === this.said) {
            return undefined;
        }
        this.said = name;
        return name;
    }

    state(): TitleState {
        return { session: this.session, off: this.off, custom: this.custom, ai: this.ai, said: this.said };
    }

    /** A new session: nothing of the last one's file holds for it. */
    protected forget(): void {
        this.path = undefined;
        this.off = 0;
        this.custom = '';
        this.ai = '';
    }

    /** Takes each whole line of `data`; the bytes taken, up to the end of the last whole line. What follows it is a
     * line the next piece goes on with, or, at the file's end, one Claude is still writing: read again next time. */
    protected lines(data: Uint8Array): number {
        let start = 0;
        for (let nl = data.indexOf(kNewline); nl !== -1; nl = data.indexOf(kNewline, start)) {
            this.line(data.subarray(start, nl));
            start = nl + 1;
        }
        return start;
    }

    /** One whole line of the transcript. */
    protected line(bytes: Uint8Array): void {
        const text = Buffer.from(bytes.buffer, bytes.byteOffset, bytes.byteLength);
        if (!text.includes('-title"')) {
            return;     // most lines: the conversation itself, never parsed here
        }
        let m: unknown;
        try {
            m = JSON.parse(text.toString('utf8'));
        } catch {
            return;     // not a line of Claude's (it writes whole JSON lines); nothing to take
        }
        if (typeof m !== 'object' || m === null) {
            return;
        }
        const o = m as Record<string, unknown>;
        if (o['type'] === 'custom-title' && typeof o['customTitle'] === 'string') {
            this.take('custom', o['customTitle'].trim());
        } else if (o['type'] === 'ai-title' && typeof o['aiTitle'] === 'string') {
            this.take('ai', o['aiTitle'].trim());
        }
    }

    protected take(kind: 'custom' | 'ai', name: string): void {
        if (name === '') {
            return;
        }
        if (kind === 'custom') {
            this.custom = name;
        } else {
            this.ai = name;
        }
    }

    protected title(): string {
        return this.custom !== '' ? this.custom : this.ai;
    }

    /** The session's file: where Claude names it from the working directory, else (a directory name Claude shortened)
     * the one of that name in any project's folder; kept once found. */
    private locate(): string | undefined {
        if (this.path !== undefined) {
            return this.path;
        }
        const file = `${this.session}.jsonl`;
        const named = `${this.projects}/${projectFolder(this.cwd)}/${file}`;
        if (this.files.read(named, 0, 0) !== undefined) {
            this.path = named;
            return named;
        }
        for (const dir of this.files.list(this.projects)) {
            const path = `${this.projects}/${dir}/${file}`;
            if (this.files.read(path, 0, 0) !== undefined) {
                this.path = path;
                return path;
            }
        }
        return undefined;
    }
}

function concat(a: Uint8Array, b: Uint8Array): Uint8Array {
    const out = new Uint8Array(a.length + b.length);
    out.set(a, 0);
    out.set(b, a.length);
    return out;
}
