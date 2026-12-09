// Unit tests of the TypeScript PNG codec and scaler (src/png.ts): every colour type and bit depth, a palette and its
// transparency, Adam7 interlacing, and damaged files. PNGs are built here byte by byte; no disk, no clock.

import assert from 'node:assert/strict';
import { test } from 'node:test';
import { deflateSync } from 'node:zlib';

import { decodePng, encodePng, scaleDown, type Rgba } from '../../src/png.js';

/** A PNG of the given header fields and filtered scanlines (`rows`, already with their filter bytes), and more chunks. */
function png(width: number, height: number, depth: number, colour: number, interlace: number, rows: Buffer,
    extra: [string, Buffer][] = []): Buffer {
    const chunk = (type: string, body: Buffer): Buffer => {
        const head = Buffer.alloc(8);
        head.writeUInt32BE(body.length, 0);
        head.write(type, 4, 'latin1');
        return Buffer.concat([head, body, Buffer.alloc(4)]); // the CRC is not checked on reading
    };
    const ihdr = Buffer.alloc(13);
    ihdr.writeUInt32BE(width, 0);
    ihdr.writeUInt32BE(height, 4);
    ihdr[8] = depth;
    ihdr[9] = colour;
    ihdr[12] = interlace;
    return Buffer.concat([Buffer.from([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]), chunk('IHDR', ihdr),
        ...extra.map(([t, b]) => chunk(t, b)), chunk('IDAT', deflateSync(rows)), chunk('IEND', Buffer.alloc(0))]);
}

function pixel(image: Rgba, x: number, y: number): number[] {
    const o = (y * image.width + x) * 4;
    return [...image.data.subarray(o, o + 4)];
}

void test('what the encoder writes, the decoder reads back exactly: RGB when opaque, RGBA when not', () => {
    const data = Buffer.alloc(7 * 5 * 4);
    for (let i = 0; i < data.length; ++i) data[i] = (i * 37) & 0xff;
    for (let i = 3; i < data.length; i += 4) data[i] = 255;
    const opaque = encodePng({ width: 7, height: 5, data });
    assert.equal(opaque[25], 2);
    assert.deepEqual(decodePng(opaque), { width: 7, height: 5, data });
    data[3] = 10;
    const clear = encodePng({ width: 7, height: 5, data });
    assert.equal(clear[25], 6);
    assert.deepEqual(decodePng(clear), { width: 7, height: 5, data });
});

void test('greyscale at 1, 2, 4, 8 and 16 bits is read, scaled to 8 bits', () => {
    // Two pixels: the lowest and the highest value each depth has.
    for (const depth of [1, 2, 4]) {
        const max = (1 << depth) - 1;
        const row = Buffer.from([0, (max << (8 - 2 * depth)) & 0xff]);
        const image = decodePng(png(2, 1, depth, 0, 0, row));
        assert.ok(typeof image !== 'string', typeof image === 'string' ? image : '');
        assert.deepEqual(pixel(image, 0, 0), [0, 0, 0, 255]);
        assert.deepEqual(pixel(image, 1, 0), [255, 255, 255, 255], `depth ${String(depth)}`);
    }
    const sixteen = decodePng(png(1, 1, 16, 0, 0, Buffer.from([0, 0x80, 0x01])));
    assert.ok(typeof sixteen !== 'string');
    assert.deepEqual(pixel(sixteen, 0, 0), [0x80, 0x80, 0x80, 255]);
    // tRNS on greyscale: that one value is clear.
    const keyed = decodePng(png(2, 1, 8, 0, 0, Buffer.from([0, 7, 9]), [['tRNS', Buffer.from([0, 7])]]));
    assert.ok(typeof keyed !== 'string');
    assert.deepEqual([pixel(keyed, 0, 0)[3], pixel(keyed, 1, 0)[3]], [0, 255]);
});

void test('a palette and its transparency, greyscale with alpha and 16-bit RGBA are read', () => {
    const plte = Buffer.from([255, 0, 0, 0, 255, 0, 0, 0, 255]);
    const indexed = decodePng(png(3, 1, 2, 3, 0, Buffer.from([0, 0b00011000]), [['PLTE', plte], ['tRNS', Buffer.from([128])]]));
    assert.ok(typeof indexed !== 'string', typeof indexed === 'string' ? indexed : '');
    assert.deepEqual([pixel(indexed, 0, 0), pixel(indexed, 1, 0), pixel(indexed, 2, 0)],
        [[255, 0, 0, 128], [0, 255, 0, 255], [0, 0, 255, 255]]);
    const greyAlpha = decodePng(png(1, 1, 8, 4, 0, Buffer.from([0, 200, 50])));
    assert.ok(typeof greyAlpha !== 'string');
    assert.deepEqual(pixel(greyAlpha, 0, 0), [200, 200, 200, 50]);
    const deep = decodePng(png(1, 1, 16, 6, 0, Buffer.from([0, 1, 0, 2, 0, 3, 0, 4, 0])));
    assert.ok(typeof deep !== 'string');
    assert.deepEqual(pixel(deep, 0, 0), [1, 2, 3, 4]);
});

void test('each row filter is undone: none, sub, up, average and Paeth', () => {
    // A 2 x 5 RGB image, one filter a row, each row's bytes chosen so the result is known.
    const rows = Buffer.from([
        0, 10, 20, 30, 40, 50, 60,          // none
        1, 10, 20, 30, 1, 1, 1,             // sub: 10 20 30 11 21 31
        2, 1, 1, 1, 1, 1, 1,                // up: 11 21 31 12 22 32
        3, 2, 2, 2, 2, 2, 2,                // average: 7 12 17, then (7+12)/2=9+2=11, (12+22)/2=17+2=19, (17+32)/2=24+2=26
        4, 0, 0, 0, 0, 0, 0,                // Paeth: up for the first pixel (7 12 17), then nearest of left, up, up-left
    ]);
    const image = decodePng(png(2, 5, 8, 2, 0, rows));
    assert.ok(typeof image !== 'string');
    assert.deepEqual([pixel(image, 0, 0), pixel(image, 1, 0)], [[10, 20, 30, 255], [40, 50, 60, 255]]);
    assert.deepEqual([pixel(image, 0, 1), pixel(image, 1, 1)], [[10, 20, 30, 255], [11, 21, 31, 255]]);
    assert.deepEqual([pixel(image, 0, 2), pixel(image, 1, 2)], [[11, 21, 31, 255], [12, 22, 32, 255]]);
    assert.deepEqual([pixel(image, 0, 3), pixel(image, 1, 3)], [[7, 12, 17, 255], [11, 19, 26, 255]]);
    assert.deepEqual(pixel(image, 0, 4), [7, 12, 17, 255]);
});

void test('an Adam7-interlaced PNG is read as the same image as a plain one', () => {
    const width = 10, height = 9;
    const value = (x: number, y: number): number => (x * 23 + y * 7) & 0xff;
    const plain = Buffer.alloc(height * (width + 1));
    for (let y = 0; y < height; ++y) for (let x = 0; x < width; ++x) plain[y * (width + 1) + 1 + x] = value(x, y);
    const passes = [[0, 0, 8, 8], [4, 0, 8, 8], [0, 4, 4, 8], [2, 0, 4, 4], [0, 2, 2, 4], [1, 0, 2, 2], [0, 1, 1, 2]];
    const parts: number[] = [];
    for (const [x0 = 0, y0 = 0, dx = 1, dy = 1] of passes) {
        if (x0 >= width || y0 >= height) continue;
        for (let y = y0; y < height; y += dy) {
            parts.push(0);
            for (let x = x0; x < width; x += dx) parts.push(value(x, y));
        }
    }
    const a = decodePng(png(width, height, 8, 0, 0, plain));
    const b = decodePng(png(width, height, 8, 0, 1, Buffer.from(parts)));
    assert.ok(typeof a !== 'string' && typeof b !== 'string');
    assert.deepEqual(b, a);
});

void test('a damaged or unreadable PNG says why, and never throws', () => {
    assert.equal(decodePng(Buffer.from('not a png')), 'not a PNG');
    const good = png(1, 1, 8, 2, 0, Buffer.from([0, 1, 2, 3]));
    assert.equal(decodePng(good.subarray(0, good.length - 16)), 'a chunk runs past the end');
    assert.equal(decodePng(png(1, 1, 8, 2, 0, Buffer.from([0, 1]))), 'its pixels end early');
    assert.equal(decodePng(png(1, 1, 8, 2, 0, Buffer.from([9, 1, 2, 3]))), 'a row filter the standard does not have');
    assert.equal(decodePng(png(1, 1, 3, 2, 0, Buffer.from([0, 1, 2, 3]))), 'bit depth 3 with colour type 2');
    assert.equal(decodePng(png(1, 1, 8, 3, 0, Buffer.from([0, 0]))), 'no palette');
    assert.match(decodePng(png(9000, 9000, 8, 2, 0, Buffer.alloc(1))) as string, /past the 67108864 decoded here/);
});

void test('scaling down averages the area each pixel covers, weighted by alpha', () => {
    // 4 x 2 to 2 x 1: each output pixel is a 2 x 2 block.
    const data = Buffer.from([
        0, 0, 0, 255, 100, 100, 100, 255, 255, 0, 0, 255, 0, 0, 255, 0,
        200, 200, 200, 255, 100, 100, 100, 255, 255, 0, 0, 255, 0, 0, 255, 0,
    ]);
    const out = scaleDown({ width: 4, height: 2, data }, 2, 1);
    // The left block: opaque, a plain average. The right block: the clear blue counts for nothing but alpha.
    assert.deepEqual([...out.data], [100, 100, 100, 255, 255, 0, 0, 128]);
    // A third: each output pixel covers one and a third source pixels.
    const thirds = scaleDown({ width: 4, height: 1, data: Buffer.from([0, 0, 0, 255, 90, 90, 90, 255, 180, 180, 180, 255, 255, 255, 255, 255]) }, 3, 1);
    assert.deepEqual([...thirds.data].filter((_, i) => i % 4 === 0), [22, 135, 236]);
});
