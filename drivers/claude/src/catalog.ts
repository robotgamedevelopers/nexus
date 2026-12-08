// The model a session on Claude's default starts on: the first of Claude's catalog (main.ts writes it to
// ~/.nexus/server/catalogs/claude.json). Given at the harness's start, never set after it where the catalog is already
// known: Claude shows a model set after its start in the conversation as the person's /model, so a driver started again
// (a handover, a resume) would look like the person switching models (docs/roadmap.sexp, t-takeover-no-interrupt).

/** What an effort level, or the id a model resolves to, in the catalog may be: a plain identifier. */
export const kIdentifier = /^[A-Za-z0-9][A-Za-z0-9._:/-]{0,127}$/u;

/**
 * What a model name in the catalog may be (main.ts writes only such names): a plain identifier that may end in one
 * bracketed suffix of 1 to 16 letters and digits, at most 128 characters in all. Claude Code names its 1M-context
 * variants so: supportedModels() gives Fable as "claude-fable-5-2[1m]", the value --model and setModel take. No space,
 * quote or shell metacharacter, and no bracket anywhere else (src/window_app.cpp modelValue is the same grammar).
 */
export const kModelName = /^(?=.{1,128}$)[A-Za-z0-9][A-Za-z0-9._:/-]*(?:\[[A-Za-z0-9]{1,16}\])?$/u;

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
