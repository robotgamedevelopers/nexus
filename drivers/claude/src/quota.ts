// The RPC and Claude drivers ship the same quota.json. Validate the Claude row
// before opening a session so a broken installation cannot misclassify a limit.
import { readFileSync } from 'node:fs';
import { z } from 'zod';

const text = z.string().trim().min(1);
const minutes = z.number().int().positive().max(525600);
const windowRule = z.union([
    z.strictObject({ type: z.enum(['five_hour', 'seven_day']), minutes }),
    z.strictObject({ type: text, minutes, model: text }),
]);
const rules = z.object({ harnesses: z.object({ claude: z.object({
    windows: z.array(windowRule).min(1).refine((rows) => new Set(rows.map((r) => r.type)).size === rows.length),
    modelLimitPattern: text,
    accountLimitPattern: text,
}) }) });

export function readQuotaRules(read = () => readFileSync(new URL('quota.json', import.meta.url), 'utf8')) {
    let source: string;
    try {
        source = read();
    } catch {
        throw new Error('Cannot read quota.json beside the Claude driver. Reinstall the driver.');
    }
    try {
        const row = rules.parse(JSON.parse(source)).harnesses.claude;
        return {
            windows: row.windows,
            modelLimit: new RegExp(row.modelLimitPattern, 'i'),
            accountLimit: new RegExp(row.accountLimitPattern, 'i'),
        };
    } catch {
        throw new Error('Invalid quota.json. Check the Claude windows and limit patterns, then rebuild the driver.');
    }
}
