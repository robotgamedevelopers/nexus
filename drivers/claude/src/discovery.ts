// A Claude session's advertised models belong to the signed-in account. Refresh on a real session
// after a day or a server /update. Several drivers can start on that account together.
import { randomUUID } from 'node:crypto';
import { readFileSync } from 'node:fs';
import { rename, rm, writeFile } from 'node:fs/promises';
import { join } from 'node:path';
import { lockCatalog } from './catalog-lock.js';
import { isAccountName } from './account.js';
import { firstCatalogModel, kIdentifier, kModelName } from './catalog.js';

interface ModelRow { value: string; supportedEffortLevels?: readonly string[]; resolvedModel?: string }
interface CacheStamp { checked?: unknown; generation?: unknown }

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

export async function sessionModel(directory: string, account: string, captured: string | undefined,
    discover: () => Promise<readonly ModelRow[]>, now: () => number = Date.now): Promise<string | undefined> {
    const folder = catalogAccount(directory, account);
    function cached(): { first: string | undefined; refresh: boolean } {
        const previous = readAccountCatalog(folder);
        const first = firstCatalogModel(previous);
        if (captured === undefined || refreshGeneration(directory) !== captured) return { first, refresh: false };
        if (first !== undefined && previous !== undefined) {
            const stamp = JSON.parse(previous) as CacheStamp;
            if (stamp.generation === captured && typeof stamp.checked === 'number') {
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
        const models = Object.fromEntries(rows.filter(row => row.value !== 'default' && kModelName.test(row.value))
            .map(row => [row.value, row.supportedEffortLevels?.filter(effort => kIdentifier.test(effort)) ?? []]));
        const order = Object.keys(models);
        if (!order.length || refreshGeneration(directory) !== captured) return first;
        const resolved = Object.fromEntries(rows.flatMap(row => row.resolvedModel && kIdentifier.test(row.resolvedModel)
            && Object.hasOwn(models, row.value) ? [[row.value, row.resolvedModel]] : []));
        const catalog = { order, models, resolved };
        const data = JSON.stringify({ ...catalog, checked: now(), generation: captured });
        if (Buffer.byteLength(data) > 16384) return first;
        await publish(directory, JSON.stringify({ ...catalog, account }));
        await publish(folder, data);
        return order[0];
    } finally {
        await release();
    }
}
