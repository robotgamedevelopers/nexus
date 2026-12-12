// The model a session on Claude's default starts on: the first of Claude's catalog (main.ts writes it to
// ~/.nexus/server/catalogs/claude.json). Given at the harness's start, never set after it where the catalog is already
// known: Claude shows a model set after its start in the conversation as the person's /model, so a driver started again
// (a handover, a resume) would look like the person switching models (docs/roadmap.sexp, t-takeover-no-interrupt).

/** What a model name in the catalog may be (main.ts writes only such names). */
export const kModelName = /^[A-Za-z0-9][A-Za-z0-9._:/-]{0,127}$/u;

/**
 * What an SDK model value that is no catalog name may be: a model name with one closing bracketed suffix of 1 to 16
 * letters and digits, at most 128 characters. Claude Code names its 1M-context variants so: supportedModels() gives
 * Fable as "claude-fable-5-2[1m]". Such a value stays inside the driver, the string it gives Claude for --model and
 * setModel; the catalog names its row by a clean key (catalogKey) and maps the key to it in `values`. No person sees it.
 */
export const kSdkValue = /^(?=.{1,128}$)[A-Za-z0-9][A-Za-z0-9._:/-]*\[[A-Za-z0-9]{1,16}\]$/u;

/** A row of supportedModels(), as far as the catalog reads it. */
export interface ModelRow { value: string; supportedEffortLevels?: readonly string[]; resolvedModel?: string; displayName?: string }

/**
 * The catalog's name for a row whose SDK value is no clean name: the family of the id it resolves to ("fable" for
 * "claude-fable-5-2": its words without the "claude-" prefix and the version numbers), else its display name in lower
 * case, the first that is a clean name, not "default" and not `taken` (a clean value of another row, or a key given
 * already). Nothing when the value is no SDK value either, or no name fits: the row is left out.
 */
export function catalogKey(row: ModelRow, taken: ReadonlySet<string>): string | undefined {
    if (!kSdkValue.test(row.value)) return undefined;
    const family = familyOf(row.resolvedModel);
    const tag = contextTag(row.value);
    for (const key of [family, row.displayName?.toLowerCase(), family && tag ? family + '-' + tag.toLowerCase() : undefined]) {
        if (key !== undefined && key !== 'default' && kModelName.test(key) && !taken.has(key)) return key;
    }
    return undefined;
}

/** A Claude id's family: its words without the "claude-" prefix and the version numbers ("fable" for "claude-fable-5-2"). */
export function familyOf(id: string | undefined): string | undefined {
    if (!id?.startsWith('claude-')) return undefined;
    const family = id.slice('claude-'.length).split('-').filter(word => !/^[0-9]+$/u.test(word)).join('-');
    return family === '' ? undefined : family;
}

/** The context tag of an SDK value ("1m" for "claude-fable-5-2[1m]"), or nothing for a plain one. */
export function contextTag(value: string): string | undefined {
    return kSdkValue.test(value) ? value.slice(value.lastIndexOf('[') + 1, -1) : undefined;
}

/** The context an SDK value's tag names, in tokens ("1m" is 1000000, "200k" 200000); 0 for a plain value or another tag. */
export function contextSize(value: string): number {
    const match = /^([0-9]{1,6})([km])$/iu.exec(contextTag(value) ?? '');
    return match ? Number(match[1]) * (match[2]?.toLowerCase() === 'm' ? 1_000_000 : 1_000) : 0;
}

/**
 * What the picker and /model show for catalog names, only where a context size is needed to tell rows apart (Glenn,
 * 2026-12-07: "only if there are multiple fable choices at the most recent version with different contexts"): two
 * rows or more resolving to the same id, that id itself or it with a context tag, are each labelled by their family and
 * context, "fable (1M)" and "fable (standard)" (a plain value runs at the model's standard context). Every other row
 * has no label and shows its name. A label never holds the SDK value's brackets.
 */
export function contextLabels(named: readonly { key: string; row: ModelRow }[]): Record<string, string> {
    const groups = new Map<string, { key: string; row: ModelRow }[]>();
    for (const entry of named) {
        const id = entry.row.resolvedModel;
        if (id === undefined || familyOf(id) === undefined) continue;
        if (entry.row.value !== id && !(kSdkValue.test(entry.row.value) && entry.row.value.startsWith(id + '['))) continue;
        groups.set(id, [...(groups.get(id) ?? []), entry]);
    }
    const labels: Record<string, string> = {};
    for (const [id, entries] of groups) {
        const tags = new Set(entries.map(({ row }) => contextTag(row.value) ?? ''));
        if (entries.length < 2 || tags.size !== entries.length) continue;
        for (const { key, row } of entries) {
            const tag = contextTag(row.value);
            labels[key] = `${familyOf(id) ?? key} (${tag === undefined ? 'standard' : tag.toUpperCase()})`;
        }
    }
    return labels;
}

/** The value Claude is given for a catalog model name: the SDK value the catalog maps it to, or the name itself. */
export function sdkModel(model: string, catalog: string | undefined): string {
    if (catalog === undefined) return model;
    try {
        const values: unknown = (JSON.parse(catalog) as { values?: unknown }).values;
        const value: unknown = typeof values === 'object' && values !== null && Object.hasOwn(values, model)
            ? (values as Record<string, unknown>)[model] : undefined;
        return typeof value === 'string' && kSdkValue.test(value) ? value : model;
    } catch {
        return model;
    }
}

/**
 * The harness with its model set by catalog name: setModel gives Claude the SDK value the account's catalog, read at
 * the call, maps the name to (`fable` is set as "claude-fable-5-2[1m]"); undefined (Claude's default) stays so.
 */
export function withSdkModels<T extends { setModel(model?: string): Promise<void> }>(harness: T, catalog: () => string | undefined): T {
    const setModel = harness.setModel.bind(harness);
    return Object.assign(harness, {
        setModel: (model?: string) => setModel(model === undefined ? undefined : sdkModel(model, catalog())),
    });
}

/** Whether `model` (the start's --model) leaves the session on Claude's default. */
export function onDefault(model: string | undefined): boolean {
    return model === undefined || model === '' || model === 'default';
}

/** The first model of a catalog file's text, or nothing when there is none or it does not read. */
export function firstCatalogModel(text: string | undefined): string | undefined {
    if (text === undefined) return undefined;
    try {
        const data: unknown = JSON.parse(text);
        const order: unknown = typeof data === 'object' && data !== null ? (data as { order?: unknown }).order : undefined;
        const first: unknown = Array.isArray(order) ? (order as unknown[])[0] : undefined;
        return typeof first === 'string' && first !== 'default' && kModelName.test(first) ? first : undefined;
    } catch {
        return undefined;
    }
}

/** The model the harness starts on: the session's, or on Claude's default the catalog's first where it is known. */
export function startModel(model: string | undefined, catalog: string | undefined): string | undefined {
    return onDefault(model) ? firstCatalogModel(catalog) ?? model : model;
}

/**
 * The model to set in a new session once the catalog is read, or nothing: only a session on Claude's default whose start did not get the
 * catalog's first model already (no catalog was known, or its first has changed).
 */
export function modelAfterStart(model: string | undefined, started: string | undefined, order: string[]): string | undefined {
    const first = order[0];
    return onDefault(model) && first !== undefined && first !== started ? first : undefined;
}
