// Unit tests of pasted images (src/images.ts) over files held in memory: no disk, no clock, no network.

import assert from 'node:assert/strict';
import { test } from 'node:test';

import { line, settle, started } from './host.js';
import { extent, type ImageFiles, kMaxImageBytes, kMaxImages, promptImages, promptText, sniff } from '../../src/images.js';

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

void test('a pasted image the prompt names goes with it as an image block, its path kept in the text', () => {
    const prompt = `What is wrong here? incoming/${kHex}/pasted-image.png`;
    const images = promptImages(prompt, '/work', memory(base));
    assert.deepEqual(images.attached, [`incoming/${kHex}/pasted-image.png`]);
    assert.deepEqual(images.refused, []);
    assert.deepEqual(images.blocks, [{ type: 'image', source: { type: 'base64', media_type: 'image/png', data: kPng.toString('base64') } }]);
    assert.equal(promptText(prompt, images), prompt);
});

void test('nothing is read that the prompt does not name, or that is not a plain file of one name inside --cwd', () => {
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
    const images = promptImages(prompt, '/work', files);
    assert.deepEqual(images.attached, []);
    assert.deepEqual(images.refused, []);
    // A cwd that cannot be read gives nothing, and throws nothing.
    assert.deepEqual(promptImages(`incoming/${kHex}/pasted-image.png`, '/gone', files).blocks, []);
});

void test('a file swapped for a link after it was looked at is not read through the link', () => {
    // The AI may change its workspace while the driver reads it: the file was plain when looked at, and is a link to
    // an image outside the workspace by the time it is opened.
    const files = memory({
        ...base,
        [`/work/incoming/${kHex}/pasted-image.png`]: { bytes: pngOf(2, 2), link: '/home/me/private.png', swapped: true },
    });
    const images = promptImages(`incoming/${kHex}/pasted-image.png`, '/work', files);
    assert.deepEqual(images.blocks, []);
    assert.deepEqual(images.refused, []);
});

void test('a file past the cap is read only to one byte past it, to know it is an image', () => {
    const files = memory({ ...base, [`/work/incoming/${kHex}/huge.png`]: { bytes: kPng, size: 8 * 1024 * 1024 } });
    const images = promptImages(`incoming/${kHex}/huge.png`, '/work', files);
    assert.deepEqual(files.asked, [kMaxImageBytes + 1]);
    assert.equal(images.refused.length, 1);
    assert.match(images.refused[0] ?? '', /huge\.png is 8388608 bytes, past the 3932160/);
});

void test('an image Claude cannot take is not sent as one, and the AI is told why and where it is', () => {
    const files = memory({
        ...base,
        [`/work/incoming/${kHex}/big.png`]: { bytes: kPng, size: kMaxImageBytes + 1 },
        [`/work/incoming/${kHex}/wide.png`]: { bytes: pngOf(9000, 10) },
        [`/work/incoming/${kHex}/broken.png`]: { bytes: kPng.subarray(0, 12) },
    });
    const prompt = `incoming/${kHex}/big.png incoming/${kHex}/wide.png incoming/${kHex}/broken.png incoming/${kHex}/pasted-image.png`;
    const images = promptImages(prompt, '/work', files);
    assert.deepEqual(images.attached, [`incoming/${kHex}/pasted-image.png`]);
    assert.equal(images.refused.length, 3);
    assert.match(images.refused[0] ?? '', /big\.png is 3932161 bytes, past the 3932160/);
    assert.match(images.refused[1] ?? '', /wide\.png is 9000 x 10 pixels/);
    assert.match(images.refused[2] ?? '', /broken\.png is a damaged PNG/);
    assert.match(promptText(prompt, images), /\(nexus: .*big\.png.*not attached as an image\. Open it with the Read tool/);
});

void test('at most twenty images go with one prompt; the rest are named as not sent', () => {
    const entries: Record<string, Entry> = { '/work': { dir: true }, '/work/incoming': { dir: true } };
    const names: string[] = [];
    for (let i = 0; i < kMaxImages + 2; ++i) {
        const hex = i.toString(16).padStart(24, '0');
        entries[`/work/incoming/${hex}`] = { dir: true };
        entries[`/work/incoming/${hex}/p.png`] = { bytes: kPng };
        names.push(`incoming/${hex}/p.png`);
    }
    const images = promptImages(names.join('\n'), '/work', memory(entries));
    assert.equal(images.blocks.length, kMaxImages);
    assert.equal(images.refused.length, 2);
    assert.match(images.refused[0] ?? '', /past the 20 images/);
});

void test('the driver pushes a prompt with its pasted image as an image block, and tells the person of one it cannot', async () => {
    const { host, driver } = await started();
    host.files = memory({
        ...base,
        [`/work/incoming/${kOther}`]: { dir: true },
        [`/work/incoming/${kOther}/huge.png`]: { bytes: kPng, size: kMaxImageBytes + 1 },
    });
    const prompt = `Look: incoming/${kHex}/pasted-image.png and incoming/${kOther}/huge.png`;
    driver.feed(line({ kind: 'send', turn: 3, prompt }));
    await settle();
    assert.equal(host.harness.contents.length, 1);
    const content = host.harness.contents[0];
    assert.ok(Array.isArray(content));
    assert.equal(content.length, 2);
    assert.deepEqual(content[0], { type: 'text', text: `${prompt}\n\n(nexus: incoming/${kOther}/huge.png is 3932161 bytes, past the 3932160 Claude takes as an image; it was not attached as an image. Open it with the Read tool, which scales it.)` });
    assert.deepEqual(content[1], { type: 'image', source: { type: 'base64', media_type: 'image/png', data: kPng.toString('base64') } });
    const notices = host.take().filter((m) => m.kind === 'error');
    assert.equal(notices.length, 1);
    assert.match(JSON.stringify(notices[0]), /a pasted image was not given to Claude as an image: incoming\/fedcba9876543210fedcba98\/huge\.png/);
    assert.equal('turn' in (notices[0] ?? {}), false);
});

void test('a prompt with no pasted image is pushed as its text alone', async () => {
    const { host, driver } = await started();
    host.files = memory(base);
    driver.feed(line({ kind: 'send', turn: 1, prompt: 'incoming/ is a folder name, and so is this' }));
    await settle();
    assert.deepEqual(host.harness.contents, ['incoming/ is a folder name, and so is this']);
});

void test('a prompt naming a longer sibling filename does not attach an un-named prefix file', () => {
    const files = memory({
        ...base,
        [`/work/incoming/${kHex}/pasted-image.png.bak`]: { bytes: pngOf(2, 2) },
        [`/work/incoming/${kHex}/shot`]: { bytes: kPng },
        [`/work/incoming/${kHex}/shot2`]: { bytes: pngOf(3, 3) },
    });
    const images = promptImages(`Check incoming/${kHex}/pasted-image.png.bak and incoming/${kHex}/shot2`, '/work', files);
    assert.deepEqual(images.attached, [
        `incoming/${kHex}/pasted-image.png.bak`,
        `incoming/${kHex}/shot2`,
    ]);
    const sentence = promptImages(`See incoming/${kHex}/pasted-image.png.`, '/work', files);
    assert.deepEqual(sentence.attached, [`incoming/${kHex}/pasted-image.png`]);
});
