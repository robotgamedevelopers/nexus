// A Claude session's advertised models belong to the signed-in account and to the Claude Code that lists them. Refresh
// on a real session after a day, a server /update, or a start on another Claude Code version than the one that wrote
// the catalog. Several drivers can start on that account together.
import { randomUUID } from 'node:crypto';
import { readFileSync } from 'node:fs';
import { rename, rm, writeFile } from 'node:fs/promises';
import { join } from 'node:path';
import { lockCatalog } from './catalog-lock.js';
import { isAccountName } from './account.js';
import { catalogKey, contextLabels, contextSize, firstCatalogModel, kModelName, type ModelRow } from './catalog.js';

interface CacheStamp { checked?: unknown; generation?: unknown; format?: unknown; claude?: unknown }

/**
 * How rows become catalog names. A cached catalog stamped with another format is refreshed at the next start whatever
 * its age: catalogs written the morning before Fable's row was kept (2026-12-07) listed only sonnet, opus and haiku
 * for a day after the driver that keeps it was running. Raise it with any change to how rows are named or kept.
 */
export const kCatalogFormat = 2;

export function catalogAccount(directory: string, account: string): string {
    if (!isAccountName(account)) throw new Error('Invalid catalog account');
    return join(directory, 'accounts', account);
}

export function readAccountCatalog(folder: string): string | undefined {
    try {
        return readFileSync(join(folder, 'claude.json'), 'utf8');
    } catch {
        return undefined;
    }
}

export function refreshGeneration(directory: string): string | undefined {
    try {
        return readFileSync(join(directory, 'refresh-generation'), 'utf8').trim();
    } catch (error) {
        return (error as NodeJS.ErrnoException).code === 'ENOENT' ? '' : undefined;
    }
}

async function publish(folder: string, data: string): Promise<void> {
    const temp = join(folder, randomUUID());
    try {
        await writeFile(temp, data, { mode: 0o600, flag: 'wx' });
        await rename(temp, join(folder, 'claude.json'));
    } finally {
        await rm(temp, { force: true });
    }
}

/**
 * The session's first catalog model, rediscovering the account's catalog first when it is due: a day old, written
 * before the refresh generation `captured` (a server /update), in another format, or by another Claude Code than the
 * one running (`claude`, its version: undefined when it does not say). A catalog is stamped with the version that
 * wrote it, so a Claude Code updated to one that knows a new model lists it at the next start, not a day later, and a
 * /update typed before the update landed does not keep the old list for a day (2026-12-22, Opus 5.6).
 */
export async function sessionModel(directory: string, account: string, captured: string | undefined,
    discover: () => Promise<readonly ModelRow[]>, now: () => number = Date.now,
    claude: () => Promise<string | undefined> = () => Promise.resolve(undefined)): Promise<string | undefined> {
    const folder = catalogAccount(directory, account);
    const version = await claude().catch(() => undefined);
    function cached(): { first: string | undefined; refresh: boolean } {
        const previous = readAccountCatalog(folder);
        const first = firstCatalogModel(previous);
        if (captured === undefined || refreshGeneration(directory) !== captured) return { first, refresh: false };
        if (first !== undefined && previous !== undefined) {
            const stamp = JSON.parse(previous) as CacheStamp;
            if (stamp.generation === captured && stamp.format === kCatalogFormat && typeof stamp.checked === 'number'
                && (version === undefined || stamp.claude === version)) {
                const age = now() - stamp.checked;
                if (0 <= age && age < 86400_000) return { first, refresh: false };
            }
        }
        return { first, refresh: true };
    }
    const start = cached();
    if (!start.refresh) return start.first;
    const release = await lockCatalog(folder);
    try {
        const { first, refresh } = cached();
        if (!refresh) return first;
        const rows = await discover();
        // Each row by its catalog name: its value when that is a clean name, else a clean key (catalogKey) mapped to
        // the value in `values`, which only the driver reads (sdkModel). A row with neither is left out.
        // The largest context is named first, so a family's plain key ("fable") is its largest context's.
        const taken = new Set(rows.flatMap(row => kModelName.test(row.value) ? [row.value] : []));
        const keys = new Map<ModelRow, string>();
        for (const row of [...rows].sort((a, b) => contextSize(b.value) - contextSize(a.value))) {
            const key = row.value === 'default' ? undefined : kModelName.test(row.value) ? row.value : catalogKey(row, taken);
            if (key === undefined) continue;
            taken.add(key);
            keys.set(row, key);
        }
        const named = rows.flatMap(row => { const key = keys.get(row); return key === undefined ? [] : [{ key, row }]; });
        const models = Object.fromEntries(named.map(({ key, row }) =>
            [key, row.supportedEffortLevels?.filter(effort => kModelName.test(effort)) ?? []]));
        const order = Object.keys(models);
        if (!order.length || refreshGeneration(directory) !== captured) return first;
        const resolved = Object.fromEntries(named.flatMap(({ key, row }) =>
            row.resolvedModel && kModelName.test(row.resolvedModel) ? [[key, row.resolvedModel]] : []));
        const values = Object.fromEntries(named.flatMap(({ key, row }) => key === row.value ? [] : [[key, row.value]]));
        const labels = contextLabels(named);
        const catalog = { order, models, resolved, ...(Object.keys(values).length ? { values } : {}),
            ...(Object.keys(labels).length ? { labels } : {}) };
        const data = JSON.stringify({ ...catalog, checked: now(), generation: captured, format: kCatalogFormat,
            ...(version === undefined ? {} : { claude: version }) });
        if (Buffer.byteLength(data) > 16384) return first;
        await publish(directory, JSON.stringify({ ...catalog, account }));
        await publish(folder, data);
        return order[0];
    } finally {
        await release();
    }
}
