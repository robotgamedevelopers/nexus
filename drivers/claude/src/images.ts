// Images the person pasted into a prompt, given to Claude as images (docs/driver-protocol.md, "Pasted images").
//
// The window uploads a pasted image before it sends the prompt: `nexus-receive` stores it under the session's working
// directory as `incoming/<24 hex digits>/<name>` and the prompt names it by that relative path (docs/policy.md). Here
// each such path the prompt names is read, from inside `--cwd` alone, and one that is a PNG, JPEG, GIF or WebP image by
// its own bytes goes with the prompt as an image block; its path stays in the text, so the AI knows where it is.
//
// A large paste is never refused for its size (Glenn, 2026-12-09: "I need to be able to paste large images!"): one past
// what the API takes is scaled down, in memory, to fit every limit that applies, and the scaled copy is what Claude
// sees; the file on disk stays the original, and the AI is told it saw a scaled copy. The limits: 2000 pixels a side
// (the API's own limit for each image once a request holds more than 20, which a long conversation reaches, and what
// Claude Code scales its own pastes to), 3.75 MiB an image (5 MB of base64), and the prompt's images together within
// kMaxPromptImageBytes, so a prompt of twenty images stays well inside the API's request size. Only an image that
// cannot be read (damaged, or with no tool here to read its kind), or one past the twenty a prompt gives, is not sent
// as one: the prompt says so to the AI, and the driver tells the person (an `error` line without a turn, which the
// server shows as a notice).

import { execFile } from 'node:child_process';
import { accessSync, closeSync, constants, fstatSync, lstatSync, mkdtempSync, openSync, readdirSync, readFileSync, readSync,
    realpathSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { delimiter, join } from 'node:path';

import { decodePng, encodePng, type Rgba, scaleDown } from './png.js';

/** What Claude takes as one image: its encoded size (5 MB of base64, so 3.75 MiB of bytes), and a count a prompt. */
export const kMaxImageBytes = Math.floor((5 * 1024 * 1024 * 3) / 4);
export const kMaxImages = 20;
/** The side every image given is fitted within: the API's limit a side once a request holds more than 20 images. */
export const kFitSide = 2000;
/** All of one prompt's images together, as bytes (base64 is a third more): the API takes 32 MB a request, and the
 * conversation before the prompt is in it too. Each image's share is this over the prompt's images, at most
 * kMaxImageBytes. */
export const kMaxPromptImageBytes = 16 * 1024 * 1024;
/** The most bytes read of a pasted file: what nexus-receive stores (tools/nexus-receive MAX_BYTES). */
export const kMaxPasteBytes = 32 * 1024 * 1024;
/** The most pixels scaled: past it an image is a decompression bomb, not a paste (16384 x 16384). */
export const kMaxScalePixels = 16384 * 16384;

export type ImageMediaType = 'image/png' | 'image/jpeg' | 'image/gif' | 'image/webp';

export interface ImageBlock {
    type: 'image';
    source: { type: 'base64'; media_type: ImageMediaType; data: string };
}

/** One file read through a single open of it: what that open found, and at most `max` of its first bytes. */
export interface ImageRead { isFile: boolean; nlink: number; size: number; bytes: Buffer }

/** The files a prompt's images are read from: the real ones, or a test's. */
export interface ImageFiles {
    realpath(path: string): string;
    lstat(path: string): { isFile(): boolean; isDirectory(): boolean; isSymbolicLink(): boolean; size: number; nlink: number };
    readdir(path: string): string[];
    /** `root/parts...` opened once, through no symbolic link anywhere below `root`, checked and read on that handle. */
    readInside(root: string, parts: string[], max: number): ImageRead;
}

// macOS's O_NOFOLLOW_ANY (sys/fcntl.h): no symbolic link anywhere in the path; it refuses O_NOFOLLOW beside it.
const kNoFollowAny = 0x20000000;

/** The descriptor of `root/parts...`, opened through no link below `root` (which is a real path): on macOS one open
 * with O_NOFOLLOW_ANY; on Linux each folder held by descriptor and the next opened inside it through /proc. */
function openInside(root: string, parts: string[]): number {
    const { O_RDONLY, O_NOFOLLOW, O_NONBLOCK, O_DIRECTORY } = constants;
    if (process.platform === 'darwin') return openSync(join(root, ...parts), O_RDONLY | O_NONBLOCK | kNoFollowAny);
    let fd = openSync(root, O_RDONLY | O_DIRECTORY);
    try {
        for (const [i, part] of parts.entries()) {
            const flags = O_RDONLY | O_NOFOLLOW | (i === parts.length - 1 ? O_NONBLOCK : O_DIRECTORY);
            const next = openSync(`/proc/self/fd/${String(fd)}/${part}`, flags);
            closeSync(fd);
            fd = next;
        }
    } catch (e) {
        closeSync(fd);
        throw e;
    }
    return fd;
}

export const kNodeFiles: ImageFiles = {
    realpath: (p) => realpathSync(p),
    lstat: (p) => lstatSync(p),
    readdir: (p) => readdirSync(p),
    readInside: (root, parts, max) => {
        const fd = openInside(root, parts);
        try {
            const st = fstatSync(fd);
            const out: ImageRead = { isFile: st.isFile(), nlink: st.nlink, size: st.size, bytes: Buffer.alloc(0) };
            if (!out.isFile) return out;
            const buf = Buffer.alloc(Math.min(max, st.size));
            let got = 0;
            while (got < buf.length) {
                const n = readSync(fd, buf, got, buf.length - got, null);
                if (n === 0) break;
                got += n;
            }
            out.bytes = buf.subarray(0, got);
            return out;
        } finally {
            closeSync(fd);
        }
    },
};

export interface PromptImages {
    blocks: ImageBlock[];
    /** The paths given as images, in the prompt's order. */
    attached: string[];
    /** For each pasted image not given as one, why, in words for the person and the AI. */
    refused: string[];
    /** For each image given scaled, what the AI saw of it, in words for the AI. */
    scaled: string[];
}

/** The kind by the magic bytes, or undefined. */
export function sniff(b: Buffer): ImageMediaType | undefined {
    if (b.length >= 8 && b.subarray(0, 8).equals(Buffer.from([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]))) return 'image/png';
    if (b.length >= 3 && b[0] === 0xff && b[1] === 0xd8 && b[2] === 0xff) return 'image/jpeg';
    if (b.length >= 6 && (b.toString('latin1', 0, 6) === 'GIF87a' || b.toString('latin1', 0, 6) === 'GIF89a')) return 'image/gif';
    if (b.length >= 12 && b.toString('latin1', 0, 4) === 'RIFF' && b.toString('latin1', 8, 12) === 'WEBP') return 'image/webp';
    return undefined;
}

/** The extent its header gives, or undefined (src/image_check.cpp reads the same). */
export function extent(b: Buffer, kind: ImageMediaType): [number, number] | undefined {
    switch (kind) {
    case 'image/png':
        return b.length >= 24 && b.toString('latin1', 12, 16) === 'IHDR' ? [b.readUInt32BE(16), b.readUInt32BE(20)] : undefined;
    case 'image/gif':
        return b.length >= 10 ? [b.readUInt16LE(6), b.readUInt16LE(8)] : undefined;
    case 'image/webp': {
        if (b.length < 30) return undefined;
        const chunk = b.toString('latin1', 12, 16);
        if (chunk === 'VP8X') return [b.readUIntLE(24, 3) + 1, b.readUIntLE(27, 3) + 1];
        if (chunk === 'VP8 ') return [b.readUInt16LE(26) & 0x3fff, b.readUInt16LE(28) & 0x3fff];
        if (chunk === 'VP8L' && b[20] === 0x2f) {
            const bits = b.readUInt32LE(21);
            return [(bits & 0x3fff) + 1, ((bits >>> 14) & 0x3fff) + 1];
        }
        return undefined;
    }
    case 'image/jpeg': {
        let at = 2;
        while (at + 4 <= b.length) {
            if (b[at] !== 0xff) return undefined;
            const marker = b[at + 1] ?? 0;
            if (marker === 0xff) { at += 1; continue; }
            if (marker === 0xd8 || (marker >= 0xd0 && marker <= 0xd7) || marker === 0x01) { at += 2; continue; }
            if (marker === 0xd9 || marker === 0xda) return undefined;
            const length = b.readUInt16BE(at + 2);
            if (length < 2) return undefined;
            if (marker >= 0xc0 && marker <= 0xcf && marker !== 0xc4 && marker !== 0xc8 && marker !== 0xcc)
                return at + 9 <= b.length ? [b.readUInt16BE(at + 7), b.readUInt16BE(at + 5)] : undefined;
            at += 2 + length;
        }
        return undefined;
    }
    }
}

const kIncoming = /(?:^|[^A-Za-z0-9_./-])incoming\/([0-9a-f]{24})\//g;

/** Whether `prompt` names a file in an incoming folder at all: none, and there is nothing to read. */
export function namesIncoming(prompt: string): boolean {
    return /(?:^|[^A-Za-z0-9_./-])incoming\/[0-9a-f]{24}\//.test(prompt);
}

/** Makes images smaller: `bytes`, an image of `kind`, scaled so its longer side is `side` pixels (never larger than it
 * is), encoded as `to` (a JPEG at quality 85); undefined when this scaler cannot read or write it. */
export interface ImageScaler {
    scale(bytes: Buffer, kind: ImageMediaType, side: number, to: 'image/png' | 'image/jpeg'): Promise<Buffer | undefined>;
}

/** The longer side `side`, the ratio kept, each side at least one pixel. */
export function fitted(size: readonly [number, number], side: number): [number, number] {
    const k = Math.min(1, side / Math.max(size[0], size[1]));
    return [Math.max(1, Math.round(size[0] * k)), Math.max(1, Math.round(size[1] * k))];
}

/** PNG to PNG in TypeScript alone (png.ts), on any machine: the last of the host's scalers. The last image decoded is
 * kept, so the tries at smaller sides decode it once. */
export function pngScaler(): ImageScaler {
    let last: { bytes: Buffer; image: Rgba } | undefined;
    return {
        scale: (bytes, kind, side, to) => {
            if (kind !== 'image/png' || to !== 'image/png') return Promise.resolve(undefined);
            if (last?.bytes !== bytes) {
                const image = decodePng(bytes);
                if (typeof image === 'string') return Promise.resolve(undefined);
                last = { bytes, image };
            }
            const [w, h] = fitted([last.image.width, last.image.height], side);
            return Promise.resolve(encodePng(scaleDown(last.image, w, h)));
        },
    };
}

/** Runs `file` with `args`, answering whether it exited 0 (in at most two minutes). */
export type RunTool = (file: string, args: string[]) => Promise<boolean>;

const kRunTool: RunTool = (file, args) => new Promise((resolve) => {
    execFile(file, args, { timeout: 120_000, maxBuffer: 1024 * 1024 }, (error) => { resolve(error === null); });
});

/** The first of `names` an executable on the PATH, or undefined. */
function onPath(names: readonly string[], path = process.env['PATH'] ?? ''): string | undefined {
    for (const name of names) {
        for (const dir of path.split(delimiter)) {
            if (dir === '') continue;
            try {
                accessSync(join(dir, name), constants.X_OK);
                return join(dir, name);
            } catch {
                // not here
            }
        }
    }
    return undefined;
}

/** The machine's own image tool: sips on macOS (ImageIO, every kind), else ImageMagick's magick or convert when the
 * PATH has one; null (as `tool` null), so the TypeScript scaler is all there is, when it has none. The bytes go through a folder
 * of the driver's own (mode 0700), never the AI's file, which the AI may change meanwhile. */
export function systemScaler(tool: string | null = process.platform === 'darwin' ? '/usr/bin/sips' : onPath(['magick', 'convert']) ?? null,
    run: RunTool = kRunTool): ImageScaler | null {
    if (tool === null) return null;
    const sips = tool.endsWith('/sips');
    const ext: Record<ImageMediaType, string> = { 'image/png': 'png', 'image/jpeg': 'jpg', 'image/gif': 'gif', 'image/webp': 'webp' };
    return {
        scale: async (bytes, kind, side, to) => {
            const dir = mkdtempSync(join(tmpdir(), 'nexus-image-'));
            try {
                const input = join(dir, `in.${ext[kind]}`);
                const output = join(dir, `out.${ext[to]}`);
                writeFileSync(input, bytes, { mode: 0o600 });
                const jpeg = to === 'image/jpeg';
                const args = sips
                    ? ['-s', 'format', jpeg ? 'jpeg' : 'png', ...(jpeg ? ['-s', 'formatOptions', '85'] : []), '-Z', String(side), input, '--out', output]
                    : [`${input}[0]`, '-auto-orient', '-resize', `${String(side)}x${String(side)}>`, ...(jpeg ? ['-quality', '85'] : []), output];
                if (!await run(tool, args)) return undefined;
                return readFileSync(output);
            } catch {
                return undefined;
            } finally {
                rmSync(dir, { recursive: true, force: true });
            }
        },
    };
}

/** The machine's tool first, then the TypeScript scaler for a PNG it cannot take (or when there is none: null). */
export function hostScaler(first: ImageScaler | null = systemScaler()): ImageScaler {
    const last = pngScaler();
    return {
        scale: async (bytes, kind, side, to) => await first?.scale(bytes, kind, side, to) ?? await last.scale(bytes, kind, side, to),
    };
}

/** One image as it is given: its bytes and kind, its size, and whether it was scaled. */
export interface Fitted { bytes: Buffer; kind: ImageMediaType; size: [number, number]; scaled: boolean }

/**
 * `bytes`, an image of `kind` and `size`, within kFitSide a side and `budget` bytes: as it is when it fits; else
 * scaled to kFitSide (a PNG, GIF or WebP as a PNG, a JPEG as a JPEG), then as a JPEG at that side, then smaller, until
 * it fits. Or why it cannot be: no scaler here reads it.
 */
export async function fitImage(bytes: Buffer, kind: ImageMediaType, size: [number, number], budget: number,
    scaler: ImageScaler): Promise<Fitted | string> {
    if (Math.max(size[0], size[1]) <= kFitSide && bytes.length <= budget) return { bytes, kind, size, scaled: false };
    if (size[0] * size[1] > kMaxScalePixels)
        return `it is ${String(size[0])} x ${String(size[1])} pixels, past the ${String(kMaxScalePixels)} pixels nexus scales`;
    let side = Math.min(kFitSide, Math.max(size[0], size[1]));
    let to: 'image/png' | 'image/jpeg' = kind === 'image/jpeg' ? 'image/jpeg' : 'image/png';
    let jpegTried = false;
    for (let attempt = 0; attempt < 12; ++attempt) {
        const out = await scaler.scale(bytes, kind, side, to);
        const got = out === undefined ? undefined : sniff(out);
        const outSize = out === undefined || got === undefined ? undefined : extent(out, got);
        const ok = out !== undefined && got === to && outSize !== undefined && outSize[0] > 0 && outSize[1] > 0
            && Math.max(outSize[0], outSize[1]) <= side;
        if (to === 'image/jpeg' && kind !== 'image/jpeg' && !ok) {
            // No JPEG from this scaler (the TypeScript one writes PNG alone): a smaller PNG instead.
            to = 'image/png';
            jpegTried = true;
            side = Math.max(1, Math.floor(side * 0.7));
            continue;
        }
        if (!ok) return `no image tool on this machine could read this ${kind.slice(6).toUpperCase()}`;
        if (out.length <= budget) return { bytes: out, kind: to, size: outSize, scaled: true };
        if (to === 'image/png' && !jpegTried) {
            to = 'image/jpeg';
            jpegTried = true;
            continue;
        }
        side = Math.floor(side * Math.min(0.9, Math.sqrt(budget / out.length) * 0.95));
        if (side < 16) break;
    }
    return `it could not be made as small as ${String(budget)} bytes`;
}

/**
 * The images `prompt` names under `cwd`'s incoming folder. Only a folder `incoming/<24 hex>` directly in the real
 * `cwd`, not a symlink, and only files in it the prompt names whole (`incoming/<hex>/<name>`), each a regular file of
 * one name, not a symlink; a file that is no image by its bytes (a pasted text) is left as the path it is. Each image
 * is fitted to every limit (fitImage), its share of kMaxPromptImageBytes its budget.
 */
export async function promptImages(prompt: string, cwd: string, files: ImageFiles = kNodeFiles,
    scaler: ImageScaler = hostScaler()): Promise<PromptImages> {
    const out: PromptImages = { blocks: [], attached: [], refused: [], scaled: [] };
    let root: string;
    try {
        root = files.realpath(cwd);
    } catch {
        return out;
    }
    // Each folder named, and where each naming of it starts (at its `incoming/`, never inside a longer path).
    const folders = new Map<string, number[]>();
    for (const m of prompt.matchAll(kIncoming)) {
        const hex = m[1] ?? '';
        const start = m.index + m[0].indexOf('incoming/');
        folders.set(hex, [...(folders.get(hex) ?? []), start]);
    }
    const named: { at: number; relative: string; parts: string[] }[] = [];
    for (const [hex, starts] of folders) {
        const folder = join(root, 'incoming', hex);
        let names: string[];
        try {
            const st = files.lstat(folder);
            if (!st.isDirectory() || st.isSymbolicLink() || files.realpath(folder) !== folder) continue;
            names = files.readdir(folder);
        } catch {
            continue;
        }
        for (const name of names) {
            if (name.startsWith('.') || name.includes('/')) continue;
            const relative = `incoming/${hex}/${name}`;
            const at = starts.find((s) => prompt.startsWith(relative, s));
            if (at !== undefined) named.push({ at, relative, parts: ['incoming', hex, name] });
        }
    }
    named.sort((a, b) => a.at - b.at);
    const read: { relative: string; bytes: Buffer; kind: ImageMediaType; size: [number, number] }[] = [];
    for (const { relative, parts } of named) {
        // The AI may change its workspace meanwhile: the file is opened once, through no link, and checked and read on
        // that one handle, never past the cap (one byte more says it is past).
        let bytes: Buffer;
        try {
            const got = files.readInside(root, parts, kMaxPasteBytes + 1);
            if (!got.isFile || got.nlink !== 1) continue;
            if (got.bytes.length > kMaxPasteBytes) {
                // Only an image is refused for its size: its first bytes say.
                if (sniff(got.bytes.subarray(0, 64)) !== undefined)
                    out.refused.push(`${relative} is ${String(got.size)} bytes, past the ${String(kMaxPasteBytes)} a pasted file may be`);
                continue;
            }
            bytes = got.bytes;
        } catch {
            continue;
        }
        const kind = sniff(bytes);
        if (kind === undefined) continue;
        const size = extent(bytes, kind);
        if (size === undefined || size[0] === 0 || size[1] === 0) {
            out.refused.push(`${relative} is a damaged ${kind.slice(6).toUpperCase()}: no size could be read`);
            continue;
        }
        if (read.length >= kMaxImages) {
            out.refused.push(`${relative} is past the ${String(kMaxImages)} images one prompt gives Claude`);
            continue;
        }
        read.push({ relative, bytes, kind, size });
    }
    const budget = Math.min(kMaxImageBytes, Math.floor(kMaxPromptImageBytes / Math.max(1, read.length)));
    for (const { relative, bytes, kind, size } of read) {
        const fit = await fitImage(bytes, kind, size, budget, scaler);
        if (typeof fit === 'string') {
            out.refused.push(`${relative} could not be given as an image: ${fit}`);
            continue;
        }
        if (fit.scaled)
            out.scaled.push(`${relative} is ${String(size[0])} x ${String(size[1])} pixels and ${String(bytes.length)} bytes; `
                + `it was attached scaled to ${String(fit.size[0])} x ${String(fit.size[1])} (${fit.kind.slice(6).toUpperCase()}, `
                + `${String(fit.bytes.length)} bytes), and the file is the original`);
        out.blocks.push({ type: 'image', source: { type: 'base64', media_type: fit.kind, data: fit.bytes.toString('base64') } });
        out.attached.push(relative);
    }
    return out;
}

/** The prompt's text as Claude reads it: as typed, then a line for each pasted image given scaled, and one for each
 * not given as an image. */
export function promptText(prompt: string, images: PromptImages): string {
    const lines = [
        ...images.scaled.map((s) => `(nexus: ${s}.)`),
        ...images.refused.map((r) => `(nexus: ${r}; it was not attached as an image. Open it with the Read tool, which scales it.)`),
    ];
    return lines.length === 0 ? prompt : `${prompt}\n\n${lines.join('\n')}`;
}
