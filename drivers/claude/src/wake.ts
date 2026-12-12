// The build copies the same wake.json that nexus_rpc/backends.py reads. Only the summary goes on the wire.
// The harness still delivers the actual results in its own turn.
import { readFileSync } from 'node:fs';

import { cutAtSentence } from './protocol.js';

interface Noun { one: string; many: string }
interface WakeText {
    agents: Noun; commands: Noun; join: string; finished: string; empty: string;
    intro: string; bullet: string; maxLines: number; maxChars: number;
}
const words = JSON.parse(readFileSync(new URL('wake.json', import.meta.url), 'utf8')) as WakeText;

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
