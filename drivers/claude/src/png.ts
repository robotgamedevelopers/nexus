// A PNG decoder, area-average scaler and encoder in TypeScript alone, for pasted images that must be scaled down to
// be given to the harness (images.ts) on a machine with no image tool (a headless Linux server has no sips, and need
// not have ImageMagick). Every PNG the standard allows is read: each colour type and bit depth, a palette and its
// transparency, and Adam7 interlacing. Out is 8-bit RGB, or RGBA when any pixel is not opaque.

import { deflateSync, inflateSync } from 'node:zlib';

/** Pixels, four bytes each (RGBA, not premultiplied), row after row. */
export interface Rgba { width: number; height: number; data: Buffer }

const kSignature = Buffer.from([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]);

/** The most pixels decoded here: a PNG past it is scaled by a system tool or not at all (RGBA in memory, 4 bytes a
 * pixel: 64 million pixels is 256 MiB, 8000 x 8000 at most). */
export const kMaxDecodePixels = 64 * 1024 * 1024;

const kCrcTable = (() => {
    const t = new Int32Array(256);
    for (let n = 0; n < 256; ++n) {
        let c = n;
        for (let k = 0; k < 8; ++k) c = (c & 1) !== 0 ? 0xedb88320 ^ (c >>> 1) : c >>> 1;
        t[n] = c;
    }
    return t;
})();

function crc32(parts: Buffer[]): number {
    let c = -1;
    for (const b of parts) {
        for (const byte of b) c = (kCrcTable[(c ^ byte) & 0xff] ?? 0) ^ (c >>> 8);
    }
    return (c ^ -1) >>> 0;
}

function paeth(a: number, b: number, c: number): number {
    const p = a + b - c;
    const pa = Math.abs(p - a);
    const pb = Math.abs(p - b);
    const pc = Math.abs(p - c);
    return pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
}

/** Undoes each row's filter in place: `rows` rows of `stride` bytes, each after its filter byte, `bpp` bytes a pixel
 * (at least 1). Answers false for a filter byte the standard does not have. */
function unfilter(raw: Buffer, at: number, rows: number, stride: number, bpp: number, out: Buffer, outAt: number): boolean {
    for (let y = 0; y < rows; ++y) {
        const filter = raw[at + y * (stride + 1)];
        const src = at + y * (stride + 1) + 1;
        const dst = outAt + y * stride;
        const up = dst - stride;
        for (let x = 0; x < stride; ++x) {
            const v = raw[src + x] ?? 0;
            const a = x >= bpp ? out[dst + x - bpp] ?? 0 : 0;
            const b = y > 0 ? out[up + x] ?? 0 : 0;
            const c = y > 0 && x >= bpp ? out[up + x - bpp] ?? 0 : 0;
            switch (filter) {
            case 0: out[dst + x] = v; break;
            case 1: out[dst + x] = (v + a) & 0xff; break;
            case 2: out[dst + x] = (v + b) & 0xff; break;
            case 3: out[dst + x] = (v + ((a + b) >>> 1)) & 0xff; break;
            case 4: out[dst + x] = (v + paeth(a, b, c)) & 0xff; break;
            default: return false;
            }
        }
    }
    return true;
}

const kAdam7: readonly (readonly [number, number, number, number])[] = [
    [0, 0, 8, 8], [4, 0, 8, 8], [0, 4, 4, 8], [2, 0, 4, 4], [0, 2, 2, 4], [1, 0, 2, 2], [0, 1, 1, 2],
];

/** The image a PNG holds, or why it cannot be read here. */
export function decodePng(png: Buffer, maxPixels = kMaxDecodePixels): Rgba | string {
    if (png.length < 8 || !png.subarray(0, 8).equals(kSignature)) return 'not a PNG';
    let width = 0, height = 0, depth = 0, colour = 0, interlace = 0;
    let palette: Buffer | undefined;
    let trns: Buffer | undefined;
    const idat: Buffer[] = [];
    let at = 8;
    let sawHeader = false;
    while (at + 8 <= png.length) {
        const length = png.readUInt32BE(at);
        const type = png.toString('latin1', at + 4, at + 8);
        if (at + 12 + length > png.length) return 'a chunk runs past the end';
        const body = png.subarray(at + 8, at + 8 + length);
        if (type === 'IHDR') {
            if (length < 13) return 'a short header';
            width = body.readUInt32BE(0);
            height = body.readUInt32BE(4);
            depth = body[8] ?? 0;
            colour = body[9] ?? 0;
            interlace = body[12] ?? 0;
            sawHeader = true;
        } else if (type === 'PLTE') {
            palette = body;
        } else if (type === 'tRNS') {
            trns = body;
        } else if (type === 'IDAT') {
            idat.push(body);
        } else if (type === 'IEND') {
            break;
        }
        at += 12 + length;
    }
    if (!sawHeader || width === 0 || height === 0) return 'no size';
    if (width * height > maxPixels) return `${String(width)} x ${String(height)} pixels is past the ${String(maxPixels)} decoded here`;
    const channels = ({ 0: 1, 2: 3, 3: 1, 4: 2, 6: 4 } as Record<number, number>)[colour];
    if (channels === undefined) return `colour type ${String(colour)}`;
    const depths: Record<number, number[]> = { 0: [1, 2, 4, 8, 16], 2: [8, 16], 3: [1, 2, 4, 8], 4: [8, 16], 6: [8, 16] };
    if (!(depths[colour] ?? []).includes(depth)) return `bit depth ${String(depth)} with colour type ${String(colour)}`;
    if (colour === 3 && palette === undefined) return 'no palette';
    if (interlace > 1) return `interlace method ${String(interlace)}`;
    let raw: Buffer;
    try {
        raw = inflateSync(Buffer.concat(idat));
    } catch {
        return 'its pixels do not inflate';
    }
    const bitsPerPixel = channels * depth;
    const bpp = Math.max(1, bitsPerPixel >> 3);
    const out = Buffer.alloc(width * height * 4);
    const passes = interlace === 1 ? kAdam7 : [[0, 0, 1, 1] as const];
    let rawAt = 0;
    for (const [x0, y0, dx, dy] of passes) {
        const pw = Math.ceil((width - x0) / dx);
        const ph = Math.ceil((height - y0) / dy);
        if (pw <= 0 || ph <= 0) continue;
        const stride = Math.ceil((pw * bitsPerPixel) / 8);
        if (rawAt + ph * (stride + 1) > raw.length) return 'its pixels end early';
        const rows = Buffer.alloc(ph * stride);
        if (!unfilter(raw, rawAt, ph, stride, bpp, rows, 0)) return 'a row filter the standard does not have';
        rawAt += ph * (stride + 1);
        if (depth === 8 && (colour === 2 || colour === 6) && trns === undefined) {
            // The common case (a screenshot): 8-bit RGB or RGBA, copied straight.
            for (let y = 0; y < ph; ++y) {
                for (let x = 0, i = y * stride; x < pw; ++x, i += channels) {
                    const o = (((y0 + y * dy) * width) + x0 + x * dx) * 4;
                    out[o] = rows[i] ?? 0;
                    out[o + 1] = rows[i + 1] ?? 0;
                    out[o + 2] = rows[i + 2] ?? 0;
                    out[o + 3] = colour === 6 ? rows[i + 3] ?? 0 : 255;
                }
            }
            continue;
        }
        for (let y = 0; y < ph; ++y) {
            for (let x = 0; x < pw; ++x) {
                const o = (((y0 + y * dy) * width) + x0 + x * dx) * 4;
                const sample = (i: number): number => {
                    // Sample i of this pixel, scaled to 8 bits (16-bit samples keep their high byte).
                    if (depth === 8) return rows[y * stride + x * channels + i] ?? 0;
                    if (depth === 16) return rows[y * stride + (x * channels + i) * 2] ?? 0;
                    const bit = (x * channels + i) * depth;
                    const byte = rows[y * stride + (bit >> 3)] ?? 0;
                    return (byte >> (8 - depth - (bit & 7))) & ((1 << depth) - 1);
                };
                const wide = (i: number): number => depth === 16
                    ? ((rows[y * stride + (x * channels + i) * 2] ?? 0) << 8) | (rows[y * stride + (x * channels + i) * 2 + 1] ?? 0)
                    : sample(i);
                if (colour === 3) {
                    const index = sample(0);
                    const p = palette ?? Buffer.alloc(0);
                    out[o] = p[index * 3] ?? 0;
                    out[o + 1] = p[index * 3 + 1] ?? 0;
                    out[o + 2] = p[index * 3 + 2] ?? 0;
                    out[o + 3] = trns?.[index] ?? 255;
                } else if (colour === 0 || colour === 4) {
                    const g = depth < 8 ? Math.round((sample(0) * 255) / ((1 << depth) - 1)) : sample(0);
                    out[o] = out[o + 1] = out[o + 2] = g;
                    out[o + 3] = colour === 4 ? sample(1)
                        : trns !== undefined && trns.length >= 2 && wide(0) === trns.readUInt16BE(0) ? 0 : 255;
                } else {
                    out[o] = sample(0);
                    out[o + 1] = sample(1);
                    out[o + 2] = sample(2);
                    out[o + 3] = colour === 6 ? sample(3)
                        : trns !== undefined && trns.length >= 6 && wide(0) === trns.readUInt16BE(0)
                            && wide(1) === trns.readUInt16BE(2) && wide(2) === trns.readUInt16BE(4) ? 0 : 255;
                }
            }
        }
    }
    return { width, height, data: out };
}

/** `image` scaled down to `width` x `height` (each no larger than the image's), each pixel the alpha-weighted
 * average of the source area it covers. */
export function scaleDown(image: Rgba, width: number, height: number): Rgba {
    const out = Buffer.alloc(width * height * 4);
    const sx = image.width / width;
    const sy = image.height / height;
    const acc = new Float64Array(width * 4);
    const weight = new Float64Array(width);
    for (let oy = 0; oy < height; ++oy) {
        acc.fill(0);
        weight.fill(0);
        const top = oy * sy;
        const bottom = top + sy;
        for (let y = Math.floor(top); y < Math.min(image.height, Math.ceil(bottom)); ++y) {
            const wy = Math.min(bottom, y + 1) - Math.max(top, y);
            if (wy <= 0) continue;
            const row = y * image.width * 4;
            for (let ox = 0; ox < width; ++ox) {
                const left = ox * sx;
                const right = left + sx;
                for (let x = Math.floor(left); x < Math.min(image.width, Math.ceil(right)); ++x) {
                    const w = wy * (Math.min(right, x + 1) - Math.max(left, x));
                    if (w <= 0) continue;
                    const p = row + x * 4;
                    const a = (image.data[p + 3] ?? 0) * w;
                    acc[ox * 4] = (acc[ox * 4] ?? 0) + (image.data[p] ?? 0) * a;
                    acc[ox * 4 + 1] = (acc[ox * 4 + 1] ?? 0) + (image.data[p + 1] ?? 0) * a;
                    acc[ox * 4 + 2] = (acc[ox * 4 + 2] ?? 0) + (image.data[p + 2] ?? 0) * a;
                    acc[ox * 4 + 3] = (acc[ox * 4 + 3] ?? 0) + a;
                    weight[ox] = (weight[ox] ?? 0) + w;
                }
            }
        }
        for (let ox = 0; ox < width; ++ox) {
            const o = (oy * width + ox) * 4;
            const a = acc[ox * 4 + 3] ?? 0;
            const w = weight[ox] ?? 1;
            if (a > 0) {
                out[o] = Math.round((acc[ox * 4] ?? 0) / a);
                out[o + 1] = Math.round((acc[ox * 4 + 1] ?? 0) / a);
                out[o + 2] = Math.round((acc[ox * 4 + 2] ?? 0) / a);
            }
            out[o + 3] = Math.round(a / w);
        }
    }
    return { width, height, data: out };
}

function chunk(type: string, body: Buffer): Buffer {
    const head = Buffer.alloc(8);
    head.writeUInt32BE(body.length, 0);
    head.write(type, 4, 'latin1');
    const crc = Buffer.alloc(4);
    crc.writeUInt32BE(crc32([head.subarray(4), body]), 0);
    return Buffer.concat([head, body, crc]);
}

/** `image` as an 8-bit PNG: RGB when every pixel is opaque, else RGBA; each row's filter the one whose bytes sum
 * least (the standard's own heuristic). */
export function encodePng(image: Rgba): Buffer {
    const { width, height, data } = image;
    let opaque = true;
    for (let i = 3; i < data.length && opaque; i += 4) opaque = data[i] === 255;
    const bpp = opaque ? 3 : 4;
    const stride = width * bpp;
    const pixels = Buffer.alloc(height * stride);
    for (let i = 0, o = 0; i < data.length; i += 4) {
        pixels[o++] = data[i] ?? 0;
        pixels[o++] = data[i + 1] ?? 0;
        pixels[o++] = data[i + 2] ?? 0;
        if (!opaque) pixels[o++] = data[i + 3] ?? 0;
    }
    const filtered = Buffer.alloc(height * (stride + 1));
    const trial = Buffer.alloc(stride);
    for (let y = 0; y < height; ++y) {
        const row = y * stride;
        let bestSum = Infinity;
        for (let f = 0; f < 5; ++f) {
            let sum = 0;
            for (let x = 0; x < stride; ++x) {
                const v = pixels[row + x] ?? 0;
                const a = x >= bpp ? pixels[row + x - bpp] ?? 0 : 0;
                const b = y > 0 ? pixels[row - stride + x] ?? 0 : 0;
                const c = y > 0 && x >= bpp ? pixels[row - stride + x - bpp] ?? 0 : 0;
                const p = f === 0 ? v : f === 1 ? v - a : f === 2 ? v - b : f === 3 ? v - ((a + b) >>> 1) : v - paeth(a, b, c);
                const byte = p & 0xff;
                trial[x] = byte;
                sum += byte < 128 ? byte : 256 - byte;
                if (sum >= bestSum) break;
            }
            if (sum < bestSum) {
                bestSum = sum;
                filtered[y * (stride + 1)] = f;
                trial.copy(filtered, y * (stride + 1) + 1);
            }
        }
    }
    const header = Buffer.alloc(13);
    header.writeUInt32BE(width, 0);
    header.writeUInt32BE(height, 4);
    header[8] = 8;
    header[9] = opaque ? 2 : 6;
    return Buffer.concat([kSignature, chunk('IHDR', header), chunk('IDAT', deflateSync(filtered, { level: 6 })),
        chunk('IEND', Buffer.alloc(0))]);
}
