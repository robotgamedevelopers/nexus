// Unit tests of pasted images (src/images.ts, src/png.ts) over files held in memory: no clock, no network. The large
// images are real: the 3292 x 1176 screenshot Glenn pasted on 2026-12-09 (test/fixtures), and ones made here.

import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { join } from 'node:path';
import { test } from 'node:test';

import { result } from '../fake-harness.js';
import { line, settle, started } from './host.js';
import { extent, fitImage, hostScaler, type ImageFiles, type ImageScaler, kFitSide, kMaxImageBytes, kMaxImages, kMaxPasteBytes,
    kMaxPromptImageBytes, type PromptImages, promptImages, promptText, sniff, systemScaler } from '../../src/images.js';
import { decodePng, encodePng, type Rgba, scaleDown } from '../../src/png.js';

const kHex = '0123456789abcdef01234567';
const kOther = 'fedcba9876543210fedcba98';

// A 1 x 1 PNG, as the window encodes a pasted image.
const kPng = Buffer.from('89504e470d0a1a0a0000000d4948445200000001000000010802000000907753de0000000c4944415408d763f8cfc000000301010018dd8db00000000049454e44ae426082', 'hex');

function pngOf(w: number, h: number): Buffer {
    const b = Buffer.from(kPng);
    b.writeUInt32BE(w, 16);
    b.writeUInt32BE(h, 20);
    return b;
}

/** An entry; `swapped`: a link that a look at it by path reports as the plain file it was a moment before. */
interface Entry { bytes?: Buffer; dir?: boolean; link?: string; nlink?: number; size?: number; swapped?: boolean }

/** Files in memory: paths to entries; a link's realpath is its target. `asked` holds the most bytes each read took. */
function memory(entries: Record<string, Entry>): ImageFiles & { asked: number[] } {
    const get = (p: string): Entry => {
        const e = entries[p];
        if (e === undefined) throw new Error(`ENOENT: ${p}`);
        return e;
    };
    const asked: number[] = [];
    return {
        asked,
        realpath: (p) => { const e = get(p); return e.link ?? p; },
        lstat: (p) => {
            const e = get(p);
            const link = e.link !== undefined && e.swapped !== true;
            return {
                isFile: () => e.bytes !== undefined && !link,
                isDirectory: () => e.dir === true && !link,
                isSymbolicLink: () => link,
                size: e.size ?? e.bytes?.length ?? 0,
                nlink: e.nlink ?? 1,
            };
        },
        readdir: (p) => Object.keys(entries).filter((k) => k.startsWith(`${p}/`) && !k.slice(p.length + 1).includes('/'))
            .map((k) => k.slice(p.length + 1)),
        readInside: (root, parts, max) => {
            let p = root;
            for (const part of parts) {
                p = `${p}/${part}`;
                if (get(p).link !== undefined) throw new Error(`ELOOP: ${p}`);
            }
            const e = get(p);
            asked.push(max);
            const whole = e.bytes === undefined ? Buffer.alloc(0)
                : Buffer.concat([e.bytes, Buffer.alloc(Math.max(0, (e.size ?? 0) - e.bytes.length))]);
            return { isFile: e.bytes !== undefined, nlink: e.nlink ?? 1, size: whole.length, bytes: whole.subarray(0, max) };
        },
    };
}

const base: Record<string, Entry> = {
    '/work': { dir: true },
    '/work/incoming': { dir: true },
    [`/work/incoming/${kHex}`]: { dir: true },
    [`/work/incoming/${kHex}/pasted-image.png`]: { bytes: kPng },
};

void test('the magic bytes and the header say what an image is, never its name', () => {
    assert.equal(sniff(kPng), 'image/png');
    assert.equal(sniff(Buffer.from('GIF89a\x10\x00\x08\x00', 'latin1')), 'image/gif');
    assert.equal(sniff(Buffer.from([0xff, 0xd8, 0xff, 0xe0])), 'image/jpeg');
    assert.equal(sniff(Buffer.from('RIFF\x00\x00\x00\x00WEBPVP8L', 'latin1')), 'image/webp');
    assert.equal(sniff(Buffer.from('<svg xmlns="http://www.w3.org/2000/svg"/>')), undefined);
    assert.equal(sniff(Buffer.from('plain text named .png')), undefined);
    assert.deepEqual(extent(kPng, 'image/png'), [1, 1]);
    assert.deepEqual(extent(Buffer.from('GIF89a\x40\x01\xc8\x00', 'latin1'), 'image/gif'), [320, 200]);
});

void test('a pasted image the prompt names goes with it as an image block, its path kept in the text', async () => {
    const prompt = `What is wrong here? incoming/${kHex}/pasted-image.png`;
    const images = await promptImages(prompt, '/work', memory(base));
    assert.deepEqual(images.attached, [`incoming/${kHex}/pasted-image.png`]);
    assert.deepEqual(images.refused, []);
    assert.deepEqual(images.blocks, [{ type: 'image', source: { type: 'base64', media_type: 'image/png', data: kPng.toString('base64') } }]);
    assert.equal(promptText(prompt, images), prompt);
});

void test('nothing is read that the prompt does not name, or that is not a plain file of one name inside --cwd', async () => {
    const files = memory({
        ...base,
        [`/work/incoming/${kHex}/notes.txt`]: { bytes: Buffer.from('a pasted text') },
        [`/work/incoming/${kHex}/key.png`]: { bytes: kPng, link: '/home/me/.ssh/id.png' },
        [`/work/incoming/${kHex}/hard.png`]: { bytes: kPng, nlink: 2 },
        [`/work/incoming/${kHex}/.upload-1`]: { bytes: kPng },
        [`/work/incoming/${kOther}`]: { dir: true, link: '/elsewhere' },
        [`/work/incoming/${kOther}/x.png`]: { bytes: kPng },
    });
    const prompt = [`incoming/${kHex}/notes.txt`, `incoming/${kHex}/key.png`, `incoming/${kHex}/hard.png`,
        `incoming/${kHex}/.upload-1`, `incoming/${kOther}/x.png`, `../incoming/${kHex}/pasted-image.png`,
        `/tmp/incoming/${kHex}/pasted-image.png`, 'incoming/0123/pasted-image.png'].join(' ');
    const images = await promptImages(prompt, '/work', files);
    assert.deepEqual(images.attached, []);
    assert.deepEqual(images.refused, []);
    // A cwd that cannot be read gives nothing, and throws nothing.
    assert.deepEqual((await promptImages(`incoming/${kHex}/pasted-image.png`, '/gone', files)).blocks, []);
});

void test('a file swapped for a link after it was looked at is not read through the link', async () => {
    // The AI may change its workspace while the driver reads it: the file was plain when looked at, and is a link to
    // an image outside the workspace by the time it is opened.
    const files = memory({
        ...base,
        [`/work/incoming/${kHex}/pasted-image.png`]: { bytes: pngOf(2, 2), link: '/home/me/private.png', swapped: true },
    });
    const images = await promptImages(`incoming/${kHex}/pasted-image.png`, '/work', files);
    assert.deepEqual(images.blocks, []);
    assert.deepEqual(images.refused, []);
});

/** A scaler that writes a header-only image of the size asked for, `bytes` long (a function of the side and the kind
 * when given), and remembers each call; or reads nothing (`none`). */
function fakeScaler(bytes: number | ((side: number, to: string) => number) = 100, none = false): ImageScaler & { calls: string[] } {
    const calls: string[] = [];
    return {
        calls,
        scale: (input, kind, side, to) => {
            calls.push(`${kind}>${to}@${String(side)}`);
            if (none) return Promise.resolve(undefined);
            const size = extent(input, kind) ?? [1, 1];
            const k = Math.min(1, side / Math.max(size[0], size[1]));
            const [w, h] = [Math.max(1, Math.round(size[0] * k)), Math.max(1, Math.round(size[1] * k))];
            const n = typeof bytes === 'number' ? bytes : bytes(side, to);
            const head = to === 'image/png' ? pngOf(w, h) : jpegOf(w, h);
            return Promise.resolve(Buffer.concat([head, Buffer.alloc(Math.max(0, n - head.length))]));
        },
    };
}

/** A JPEG's start and frame header, `w` x `h`. */
function jpegOf(w: number, h: number): Buffer {
    const b = Buffer.from([0xff, 0xd8, 0xff, 0xc0, 0x00, 0x11, 0x08, 0, 0, 0, 0, 0x03]);
    b.writeUInt16BE(h, 7);
    b.writeUInt16BE(w, 9);
    return b;
}

/** Each image block's pixels, as its own header says. */
function sizes(images: PromptImages): [number, number][] {
    return images.blocks.map((b) => {
        const bytes = Buffer.from(b.source.data, 'base64');
        return extent(bytes, b.source.media_type) ?? [0, 0];
    });
}

/** Every block within every limit that applies: kFitSide a side, kMaxImageBytes each, kMaxPromptImageBytes in all, and
 * of the kind its bytes are. */
function withinLimits(images: PromptImages): void {
    let total = 0;
    for (const b of images.blocks) {
        const bytes = Buffer.from(b.source.data, 'base64');
        assert.equal(sniff(bytes), b.source.media_type);
        const size = extent(bytes, b.source.media_type);
        assert.ok(size !== undefined && size[0] > 0 && size[1] > 0);
        assert.ok(Math.max(size[0], size[1]) <= kFitSide, `${String(size[0])} x ${String(size[1])} is past ${String(kFitSide)}`);
        assert.ok(bytes.length <= kMaxImageBytes, `${String(bytes.length)} bytes is past ${String(kMaxImageBytes)}`);
        total += bytes.length;
    }
    assert.ok(total <= kMaxPromptImageBytes, `${String(total)} bytes in all is past ${String(kMaxPromptImageBytes)}`);
    assert.ok(images.blocks.length <= kMaxImages);
}

const kScreenshot = readFileSync(join(import.meta.dirname, '..', '..', '..', 'test', 'fixtures', 'pasted-screenshot-3292x1176.png'));

/** Noise (incompressible), `w` x `h`, from a fixed seed: the worst case for the bytes. */
function noise(w: number, h: number, alpha = false, seed = 1): Rgba {
    const data = Buffer.alloc(w * h * 4);
    let x = seed >>> 0;
    for (let i = 0; i < data.length; i += 4) {
        x ^= x << 13; x >>>= 0; x ^= x >>> 17; x ^= x << 5; x >>>= 0;
        data[i] = x & 0xff;
        data[i + 1] = (x >>> 8) & 0xff;
        data[i + 2] = (x >>> 16) & 0xff;
        data[i + 3] = alpha ? (x >>> 24) & 0xff : 255;
    }
    return { width: w, height: h, data };
}

void test('a file past what a paste may be is read only to one byte past it, to know it is an image', async () => {
    const files = memory({ ...base, [`/work/incoming/${kHex}/huge.png`]: { bytes: kPng, size: kMaxPasteBytes + 1 } });
    const images = await promptImages(`incoming/${kHex}/huge.png`, '/work', files, fakeScaler());
    assert.deepEqual(files.asked, [kMaxPasteBytes + 1]);
    assert.equal(images.refused.length, 1);
    assert.match(images.refused[0] ?? '', /huge\.png is 33554433 bytes, past the 33554432 a pasted file may be/);
});

void test('an image past what Claude takes is scaled to fit and given; only one that cannot be read is not', async () => {
    const files = memory({
        ...base,
        [`/work/incoming/${kHex}/big.png`]: { bytes: kPng, size: kMaxImageBytes + 1 },
        [`/work/incoming/${kHex}/wide.png`]: { bytes: pngOf(9000, 10) },
        [`/work/incoming/${kHex}/broken.png`]: { bytes: kPng.subarray(0, 12) },
    });
    const prompt = `incoming/${kHex}/big.png incoming/${kHex}/wide.png incoming/${kHex}/broken.png incoming/${kHex}/pasted-image.png`;
    const images = await promptImages(prompt, '/work', files, fakeScaler());
    assert.deepEqual(images.attached, [`incoming/${kHex}/big.png`, `incoming/${kHex}/wide.png`, `incoming/${kHex}/pasted-image.png`]);
    assert.deepEqual(sizes(images), [[1, 1], [2000, 2], [1, 1]]);
    assert.equal(images.refused.length, 1);
    assert.match(images.refused[0] ?? '', /broken\.png is a damaged PNG/);
    assert.equal(images.scaled.length, 2);
    assert.match(images.scaled[1] ?? '', /wide\.png is 9000 x 10 pixels and \d+ bytes; it was attached scaled to 2000 x 2 \(PNG, 100 bytes\), and the file is the original/);
    const said = promptText(prompt, images);
    assert.match(said, /\(nexus: incoming\/\w+\/wide\.png is 9000 x 10 pixels.*the file is the original\.\)/);
    assert.match(said, /\(nexus: .*broken\.png.*not attached as an image\. Open it with the Read tool/);
    withinLimits(images);
});

void test('an image the scaler cannot read is the one kind not given, and the AI and the person are told why', async () => {
    const files = memory({ ...base, [`/work/incoming/${kHex}/anim.gif`]: { bytes: Buffer.concat([Buffer.from('GIF89a\xa0\x0f\x10\x00', 'latin1'), Buffer.alloc(32)]) } });
    const images = await promptImages(`incoming/${kHex}/anim.gif`, '/work', files, fakeScaler(100, true));
    assert.deepEqual(images.blocks, []);
    assert.deepEqual(images.refused, [`incoming/${kHex}/anim.gif could not be given as an image: no image tool on this machine could read this GIF`]);
});

void test('the fitting goes PNG at 2000, then JPEG at 2000, then smaller, until the bytes fit', async () => {
    // A 4096 x 4096 PNG of 13 MB (the 08:58 paste of 2026-12-09 that was refused): PNG at 2000 is still 5 MB.
    const scaler = fakeScaler((side, to) => to === 'image/png' ? side * side + 1 : Math.floor((side * side) / 2));
    const fit = await fitImage(Buffer.concat([pngOf(4096, 4096), Buffer.alloc(13_000_000)]), 'image/png', [4096, 4096], kMaxImageBytes, scaler);
    assert.ok(typeof fit !== 'string');
    assert.equal(fit.kind, 'image/jpeg');
    assert.ok(fit.bytes.length <= kMaxImageBytes);
    assert.deepEqual(scaler.calls.slice(0, 2), ['image/png>image/png@2000', 'image/png>image/jpeg@2000']);
    // A scaler with no JPEG (the TypeScript one) gives a smaller PNG instead.
    const pngOnly: ImageScaler = { scale: (b, k, side, to) => to === 'image/jpeg' ? Promise.resolve(undefined) : scaler.scale(b, k, side, to) };
    const small = await fitImage(Buffer.concat([pngOf(4096, 4096), Buffer.alloc(13_000_000)]), 'image/png', [4096, 4096], kMaxImageBytes, pngOnly);
    assert.ok(typeof small !== 'string');
    assert.equal(small.kind, 'image/png');
    assert.ok(small.bytes.length <= kMaxImageBytes && Math.max(...small.size) < 2000);
    // One that fits is given as it is, unscaled.
    const as = await fitImage(kPng, 'image/png', [1, 1], kMaxImageBytes, scaler);
    assert.ok(typeof as !== 'string' && !as.scaled && as.bytes === kPng);
});

void test('at most twenty images go with one prompt; the rest are named as not sent', async () => {
    const entries: Record<string, Entry> = { '/work': { dir: true }, '/work/incoming': { dir: true } };
    const names: string[] = [];
    for (let i = 0; i < kMaxImages + 2; ++i) {
        const hex = i.toString(16).padStart(24, '0');
        entries[`/work/incoming/${hex}`] = { dir: true };
        entries[`/work/incoming/${hex}/p.png`] = { bytes: kPng };
        names.push(`incoming/${hex}/p.png`);
    }
    const images = await promptImages(names.join('\n'), '/work', memory(entries), fakeScaler());
    assert.equal(images.blocks.length, kMaxImages);
    assert.equal(images.refused.length, 2);
    assert.match(images.refused[0] ?? '', /past the 20 images/);
});

void test('the real 3292 x 1176 screenshot is given as an image, scaled to 2000 x 714 in TypeScript alone', async () => {
    assert.equal(kScreenshot.length, 546862);
    assert.deepEqual(extent(kScreenshot, 'image/png'), [3292, 1176]);
    const files = memory({ ...base, [`/work/incoming/${kHex}/pasted-image.png`]: { bytes: kScreenshot } });
    const images = await promptImages(`incoming/${kHex}/pasted-image.png Hi Rowan`, '/work', files, hostScaler(null));
    assert.deepEqual(images.refused, []);
    assert.deepEqual(images.attached, [`incoming/${kHex}/pasted-image.png`]);
    assert.deepEqual(sizes(images), [[2000, 714]]);
    withinLimits(images);
    // The scaled copy is a whole PNG: it decodes, and the notice's text is still there, not noise.
    const back = decodePng(Buffer.from(images.blocks[0]?.source.data ?? '', 'base64'));
    assert.ok(typeof back !== 'string');
    assert.equal(back.width, 2000);
    const original = decodePng(kScreenshot);
    assert.ok(typeof original !== 'string');
    const direct = scaleDown(original, 2000, 714);
    assert.ok(direct.data.equals(back.data));
});

void test('a very large paste (12000 x 600, 21 MB of noise) is scaled to fit every limit', async () => {
    const big = encodePng(noise(12000, 600));
    assert.ok(big.length > 20 * 1024 * 1024);
    const files = memory({ ...base, [`/work/incoming/${kHex}/huge.png`]: { bytes: big } });
    const images = await promptImages(`incoming/${kHex}/huge.png`, '/work', files, hostScaler(null));
    assert.deepEqual(images.refused, []);
    assert.equal(images.blocks.length, 1);
    assert.deepEqual(sizes(images), [[2000, 100]]);
    withinLimits(images);
});

void test('a paste within 2000 a side but past 3.75 MiB (2382 x 2382 of noise with alpha) is made small enough', async () => {
    const big = encodePng(noise(2382, 2382, true));
    assert.ok(big.length > kMaxImageBytes);
    const fit = await fitImage(big, 'image/png', [2382, 2382], kMaxImageBytes, hostScaler(null));
    assert.ok(typeof fit !== 'string', typeof fit === 'string' ? fit : '');
    assert.equal(fit.kind, 'image/png');
    assert.ok(fit.bytes.length <= kMaxImageBytes);
    assert.ok(Math.max(...fit.size) < 2000);
});

void test('many large images in one prompt and over a conversation all reach Claude as images within the limits', async () => {
    const { host, driver } = await started();
    const entries: Record<string, Entry> = { '/work': { dir: true }, '/work/incoming': { dir: true } };
    const turns: string[][] = [[], [], []];
    for (let i = 0; i < 30; ++i) {
        const hex = (i + 1).toString(16).padStart(24, 'a');
        entries[`/work/incoming/${hex}`] = { dir: true };
        entries[`/work/incoming/${hex}/pasted-image.png`] = { bytes: kScreenshot };
        turns[i < 20 ? 0 : i < 25 ? 1 : 2]?.push(`incoming/${hex}/pasted-image.png`);
    }
    host.files = memory(entries);
    for (const [n, names] of turns.entries()) {
        driver.feed(line({ kind: 'send', turn: n + 1, prompt: names.join('\n') }));
        await settle();
        host.harness.emit(result('session-1'));
        await settle();
    }
    assert.equal(host.harness.contents.length, 3);
    let given = 0;
    for (const content of host.harness.contents) {
        assert.ok(Array.isArray(content));
        const blocks = content.filter((c) => c.type === 'image') as unknown as PromptImages['blocks'];
        withinLimits({ blocks, attached: [], refused: [], scaled: [] });
        given += blocks.length;
    }
    assert.equal(given, 30);
    assert.deepEqual(host.take().filter((m) => m.kind === 'error'), []);
});

void test('the machine tool is run on a copy in a folder of its own: sips on macOS, else ImageMagick', async () => {
    const runs: { file: string; args: string[]; input: Buffer }[] = [];
    const run = (file: string, args: string[]): Promise<boolean> => {
        const input = args.find((a) => /in\.(png|jpg|gif|webp)(\[0\])?$/.test(a)) ?? '';
        runs.push({ file, args, input: readFileSync(input.replace(/\[0\]$/, '')) });
        return Promise.resolve(false);
    };
    const sips = systemScaler('/usr/bin/sips', run);
    assert.equal(await sips?.scale(kPng, 'image/png', 2000, 'image/jpeg'), undefined);
    const magick = systemScaler('/usr/bin/magick', run);
    assert.equal(await magick?.scale(kPng, 'image/webp', 1500, 'image/png'), undefined);
    assert.equal(runs.length, 2);
    const [first, second] = runs as [typeof runs[number], typeof runs[number]];
    assert.equal(first.file, '/usr/bin/sips');
    assert.deepEqual(first.args.slice(0, 7), ['-s', 'format', 'jpeg', '-s', 'formatOptions', '85', '-Z']);
    assert.ok(first.input.equals(kPng));
    assert.match(second.args.join(' '), /in\.webp\[0\] -auto-orient -resize 1500x1500> .*out\.png$/);
    assert.equal(systemScaler(null), null);
});

void test('on macOS, sips scales the real screenshot to fit', { skip: process.platform !== 'darwin' && 'sips is macOS only' }, async () => {
    const files = memory({ ...base, [`/work/incoming/${kHex}/pasted-image.png`]: { bytes: kScreenshot } });
    const images = await promptImages(`incoming/${kHex}/pasted-image.png`, '/work', files, hostScaler());
    assert.deepEqual(images.refused, []);
    assert.deepEqual(sizes(images), [[2000, 714]]);
    withinLimits(images);
});

void test('the driver pushes a prompt with its pasted images, a large one scaled, and tells the person of one it cannot read', async () => {
    const { host, driver } = await started();
    host.files = memory({
        ...base,
        [`/work/incoming/${kOther}`]: { dir: true },
        [`/work/incoming/${kOther}/shot.png`]: { bytes: kScreenshot },
        [`/work/incoming/${kOther}/broken.png`]: { bytes: kPng.subarray(0, 12) },
    });
    const prompt = `Look: incoming/${kHex}/pasted-image.png and incoming/${kOther}/shot.png incoming/${kOther}/broken.png`;
    driver.feed(line({ kind: 'send', turn: 3, prompt }));
    await settle();
    assert.equal(host.harness.contents.length, 1);
    const content = host.harness.contents[0];
    assert.ok(Array.isArray(content));
    assert.equal(content.length, 3);
    const head = content[0];
    assert.ok(head?.type === 'text');
    const text = head.text;
    assert.ok(text.startsWith(`${prompt}\n\n(nexus: incoming/${kOther}/shot.png is 3292 x 1176 pixels and 546862 bytes; it was attached scaled to 2000 x 714 (PNG, `));
    assert.match(text, /\n\(nexus: incoming\/fedcba9876543210fedcba98\/broken\.png is a damaged PNG: no size could be read; it was not attached as an image\./);
    assert.deepEqual(content[1], { type: 'image', source: { type: 'base64', media_type: 'image/png', data: kPng.toString('base64') } });
    assert.equal(content[2]?.type, 'image');
    const notices = host.take().filter((m) => m.kind === 'error');
    assert.equal(notices.length, 1);
    assert.match(JSON.stringify(notices[0]), /a pasted image was not given to Claude as an image: incoming\/fedcba9876543210fedcba98\/broken\.png/);
    assert.equal('turn' in (notices[0] ?? {}), false);
});

void test('a prompt with no pasted image is pushed as its text alone', async () => {
    const { host, driver } = await started();
    host.files = memory(base);
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'incoming/ is a folder name, and so is this' }));
    await settle();
    assert.deepEqual(host.harness.contents, ['incoming/ is a folder name, and so is this']);
});

void test('an image pasted while the AI works goes into the running turn with its message, scaled, and in order', async () => {
    const { host, driver } = await started();
    host.files = memory({ ...base, [`/work/incoming/${kOther}`]: { dir: true }, [`/work/incoming/${kOther}/shot.png`]: { bytes: kScreenshot } });
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'Work on.' }));
    await settle();
    driver.feed(line({ kind: 'steer', turn: 1, id: 1, text: `incoming/${kOther}/shot.png this one` }));
    driver.feed(line({ kind: 'steer', turn: 1, id: 2, text: 'and then this' }));
    await settle();
    assert.equal(host.harness.contents.length, 3);
    const [, withImage, after] = host.harness.contents;
    assert.ok(Array.isArray(withImage));
    assert.equal(withImage.length, 2);
    assert.ok(withImage[0]?.type === 'text' && withImage[0].text.startsWith(`incoming/${kOther}/shot.png this one\n\n(nexus: `));
    const blocks = withImage.filter((c) => c.type === 'image') as unknown as PromptImages['blocks'];
    withinLimits({ blocks, attached: [], refused: [], scaled: [] });
    assert.deepEqual(sizes({ blocks, attached: [], refused: [], scaled: [] }), [[2000, 714]]);
    assert.equal(after, 'and then this');
    assert.deepEqual(host.take().filter((m) => m.kind === 'error'), []);
});
