// The model a session on Claude's default starts on: the first of Claude's catalog (main.ts writes it to
// ~/.nexus/server/catalogs/claude.json). Given at the harness's start, never set after it where the catalog is already
// known: Claude shows a model set after its start in the conversation as the person's /model, so a driver started again
// (a handover, a resume) would look like the person switching models (docs/roadmap.sexp, t-takeover-no-interrupt).

/**
 * What a model name in the catalog may be (main.ts writes only such names). Claude names a model with a context window
 * other than its default by a bracketed suffix, as in claude-fable-5-2[1m]: an account given Fable that way lists it
 * only under that name, and Claude then offers no bare fable row.
 */
export const kModelName = /^[A-Za-z0-9][A-Za-z0-9._:/-]{0,127}(?:\[[A-Za-z0-9]{1,16}\])?$/u;

/** A row of Claude's supportedModels(), as far as the catalog reads it. */
export interface ModelRow {
    value: string;
    resolvedModel?: string;
    supportedEffortLevels?: string[];
}

/** The catalog Claude's model rows make (order, effort levels and resolved names), or nothing when no row is usable. */
export function catalogOf(rows: readonly ModelRow[]): { order: string[]; models: Record<string, string[]>; resolved: Record<string, string> } | undefined {
    const models = Object.fromEntries(rows.filter(row => row.value !== 'default' && kModelName.test(row.value))
        .map(row => [row.value, row.supportedEffortLevels ?? []]));
    if (Object.keys(models).length === 0) return undefined;
    const resolved = Object.fromEntries(rows.flatMap(row => row.resolvedModel && kModelName.test(row.resolvedModel) && row.value in models
        ? [[row.value, row.resolvedModel]] : []));
    return { order: Object.keys(models), models, resolved };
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
 * The model to set once the catalog is read, or nothing: only a session on Claude's default whose start did not get the
 * catalog's first model already (no catalog was known, or its first has changed).
 */
export function modelAfterStart(model: string | undefined, started: string | undefined, order: string[]): string | undefined {
    const first = order[0];
    return onDefault(model) && first !== undefined && first !== started ? first : undefined;
}
