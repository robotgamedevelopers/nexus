// Images the person pasted into a prompt, given to Claude as images (docs/driver-protocol.md, "Pasted images").
//
// The window uploads a pasted image before it sends the prompt: `nexus-receive` stores it under the session's working
// directory as `incoming/<24 hex digits>/<name>` and the prompt names it by that relative path (docs/policy.md). Here
// each such path the prompt names is read, from inside `--cwd` alone, and one that is a PNG, JPEG, GIF or WebP image by
// its own bytes goes with the prompt as an image block; its path stays in the text, so the AI knows where it is. An
// image Claude cannot take (past its size or side, or one too many) is not sent as one: the prompt says so to the AI,
// and the driver tells the person (an `error` line without a turn, which the server shows as a notice).

import { closeSync, constants, fstatSync, lstatSync, openSync, readdirSync, readSync, realpathSync } from 'node:fs';
import { join } from 'node:path';

/** What Claude takes as one image: its encoded size (5 MB of base64, so 3.75 MiB of bytes), its side, and a count. */
export const kMaxImageBytes = Math.floor((5 * 1024 * 1024 * 3) / 4);
export const kMaxImageSide = 8000;
export const kMaxImages = 20;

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

/**
 * The images `prompt` names under `cwd`'s incoming folder. Only a folder `incoming/<24 hex>` directly in the real
 * `cwd`, not a symlink, and only files in it the prompt names whole (`incoming/<hex>/<name>`), each a regular file of
 * one name, not a symlink; a file that is no image by its bytes (a pasted text) is left as the path it is.
 */
export function promptImages(prompt: string, cwd: string, files: ImageFiles = kNodeFiles): PromptImages {
    const out: PromptImages = { blocks: [], attached: [], refused: [] };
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
            const at = starts.find((s) => {
                if (!prompt.startsWith(relative, s)) return false;
                const next = prompt[s + relative.length];
                if (next === undefined) return true;
                if (next === '.') return !/[A-Za-z0-9_.-]/.test(prompt[s + relative.length + 1] ?? '');
                return !/[A-Za-z0-9_/-]/.test(next);
            });
            if (at !== undefined) named.push({ at, relative, parts: ['incoming', hex, name] });
        }
    }
    named.sort((a, b) => a.at - b.at);
    for (const { relative, parts } of named) {
        // The AI may change its workspace meanwhile: the file is opened once, through no link, and checked and read on
        // that one handle, never past the cap (one byte more says it is past).
        let bytes: Buffer;
        try {
            const got = files.readInside(root, parts, kMaxImageBytes + 1);
            if (!got.isFile || got.nlink !== 1) continue;
            if (got.bytes.length > kMaxImageBytes) {
                // Only an image is refused for its size: its first bytes say.
                if (sniff(got.bytes.subarray(0, 64)) !== undefined)
                    out.refused.push(`${relative} is ${String(got.size)} bytes, past the ${String(kMaxImageBytes)} Claude takes as an image`);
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
        if (size[0] > kMaxImageSide || size[1] > kMaxImageSide) {
            out.refused.push(`${relative} is ${String(size[0])} x ${String(size[1])} pixels, past the ${String(kMaxImageSide)} a side Claude takes`);
            continue;
        }
        if (out.blocks.length >= kMaxImages) {
            out.refused.push(`${relative} is past the ${String(kMaxImages)} images one prompt gives Claude`);
            continue;
        }
        out.blocks.push({ type: 'image', source: { type: 'base64', media_type: kind, data: bytes.toString('base64') } });
        out.attached.push(relative);
    }
    return out;
}

/** The prompt's text as Claude reads it: as typed, then a line for each pasted image not given as an image. */
export function promptText(prompt: string, images: PromptImages): string {
    if (images.refused.length === 0) return prompt;
    return `${prompt}\n\n${images.refused.map((r) => `(nexus: ${r}; it was not attached as an image. Open it with the Read tool, which scales it.)`).join('\n')}`;
}
