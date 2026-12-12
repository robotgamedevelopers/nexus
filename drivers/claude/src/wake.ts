// The build copies the same wake.json that nexus_rpc/backends.py reads. Only the summary goes on the wire.
// The harness still delivers the actual results in its own turn.
import { readFileSync } from 'node:fs';

interface Noun { one: string; many: string }
interface WakeText {
    space: string; joiner: number; regional: [number, number]; extend: [number, number][];
    agents: Noun; commands: Noun; join: string; finished: string; empty: string;
    intro: string; bullet: string; maxLines: number; maxChars: number;
}
const words = JSON.parse(readFileSync(new URL('wake.json', import.meta.url), 'utf8')) as WakeText;

// One pinned table for both drivers, independent of their runtime Unicode versions. The inclusive
// ranges are Unicode 16 Mn/Me (including both variation selectors), ZWJ and emoji skin tone modifiers.
const extend = new Set<number>();
for (const [lo, hi] of words.extend) {
    for (let point = lo; point <= hi; point++) extend.add(point);
}

function regional(c: string): boolean {
    const point = c.codePointAt(0) ?? -1;
    return point >= words.regional[0] && point <= words.regional[1];
}

function hardEnd(chars: string[], end: number): number {
    while (end > 0) {
        const next = chars[end]?.codePointAt(0) ?? -1;
        if (chars[end - 1]?.codePointAt(0) === words.joiner || extend.has(next)) {
            end--;
            continue;
        }
        if (regional(chars[end] ?? '')) {
            let first = end;
            while (first > 0 && regional(chars[first - 1] ?? '')) first--;
            if ((end - first) % 2 === 1) {
                end--;
                continue;
            }
        }
        break;
    }
    return end;
}

/** Count code points like backends.sentence_cut, inspecting only a bounded prefix. */
export function cutAtSentence(s: string, max: number): string {
    if (max <= 0) return '';
    const chars: string[] = [];
    for (const c of s) {
        chars.push(c);
        if (chars.length > max) break;
    }
    if (chars.length <= max) return s;
    let word = 0;
    for (let i = max - 2; i > 0; i--) {
        const prev = chars[i - 1] ?? '';
        if (!words.space.includes(chars[i] ?? '') || words.space.includes(prev)) continue;
        if ('.!?'.includes(prev)) return chars.slice(0, i).join('') + ' …';
        if (word === 0) word = i;
    }
    return word > 0 ? chars.slice(0, word).join('') + ' …' : chars.slice(0, hardEnd(chars, max - 1)).join('') + '…';
}

function count(n: number, noun: Noun): string {
    return String(n) + ' ' + (n === 1 ? noun.one : noun.many);
}

export function wakePrompt(results: readonly string[], commands: number): string {
    if (results.length === 0) return words.empty;
    const agents = results.length - commands;
    const parts = [];
    if (agents > 0) parts.push(count(agents, words.agents));
    if (commands > 0) parts.push(count(commands, words.commands));
    const lines = results.slice(0, words.maxLines).map((r) => words.bullet + cutAtSentence(r, words.maxChars));
    return parts.join(words.join) + words.finished + words.intro + lines.join('\n');
}
