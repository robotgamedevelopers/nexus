// The source folder the shared nexus_source cases read (tests/driver/tool_cases.json "source"), as
// drivers/rpc/test_tool_cases.py make_source builds it: the fixture copied to <tmp>/source, its files outside it, its
// links and its large files.

import {cpSync, readFileSync, symlinkSync, writeFileSync} from 'node:fs';
import {join} from 'node:path';

export interface SourceCase {
    name: string;
    arguments: Record<string, unknown>;
    want?: string;
    error?: string;
    error_starts?: string;
}

export interface SourceCorpus {
    fixture: string;
    server: {build: string; version: string};
    outside: Record<string, string>;
    links: Record<string, string>;
    large: Record<string, number>;
    cases: SourceCase[];
}

// From dist/test/unit to the repository's root.
const kRoot = new URL('../../../../../', import.meta.url);

export const kSourceCorpus = (JSON.parse(readFileSync(new URL('tests/driver/tool_cases.json', kRoot), 'utf8')) as
    {source: SourceCorpus}).source;

/** Builds the source folder in `tmp` and returns it. */
export function makeSource(tmp: string, corpus: SourceCorpus = kSourceCorpus): string {
    const root = join(tmp, 'source');
    cpSync(new URL(corpus.fixture, kRoot), root, {recursive: true});
    for (const [name, text] of Object.entries(corpus.outside)) writeFileSync(join(tmp, name), text);
    for (const [link, target] of Object.entries(corpus.links)) symlinkSync(target, join(root, link));
    for (const [name, size] of Object.entries(corpus.large)) writeFileSync(join(root, name), 'turn\n'.repeat(Math.floor(size / 5) + 1));
    return root;
}
