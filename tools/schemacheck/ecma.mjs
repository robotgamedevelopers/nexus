// Compiles every `pattern` and `patternProperties` key of every tool schema in each dump as an ECMAScript regular
// expression with the u flag, as JSON Schema's validators in JavaScript (Ajv) do (docs/ci-tiers.md, "Tool schemas").
// One line per refusal on standard error; exit 1 when there is one or no pattern was found, 2 usage.
//
//   node tools/schemacheck/ecma.mjs DUMP...

import { readFileSync } from 'node:fs';

const schemaValued = new Set(['items', 'additionalProperties', 'propertyNames', 'not', 'contains', 'if', 'then', 'else',
    'unevaluatedProperties', 'unevaluatedItems', 'additionalItems', 'contentSchema']);
const schemaLists = new Set(['anyOf', 'allOf', 'oneOf', 'prefixItems']);
const schemaMaps = new Set(['properties', 'patternProperties', '$defs', 'definitions', 'dependentSchemas']);

// Every [where, pattern] in a schema, by keyword: a property named "pattern" is a name, never a pattern.
function* patterns(schema, path) {
    if (!schema || typeof schema !== 'object' || Array.isArray(schema)) return;
    if (typeof schema.pattern === 'string') yield [`${path}/pattern`, schema.pattern];
    if (schema.patternProperties && typeof schema.patternProperties === 'object')
        for (const name of Object.keys(schema.patternProperties)) yield [`${path}/patternProperties`, name];
    for (const [key, value] of Object.entries(schema)) {
        if (schemaValued.has(key)) {
            if (Array.isArray(value) && key === 'items')
                for (const [i, sub] of value.entries()) yield* patterns(sub, `${path}/${key}/${i}`);
            else yield* patterns(value, `${path}/${key}`);
        } else if (schemaLists.has(key) && Array.isArray(value)) {
            for (const [i, sub] of value.entries()) yield* patterns(sub, `${path}/${key}/${i}`);
        } else if (schemaMaps.has(key) && value && typeof value === 'object') {
            for (const [name, sub] of Object.entries(value)) yield* patterns(sub, `${path}/${key}/${name}`);
        }
    }
}

const files = process.argv.slice(2);
if (files.length === 0) {
    process.stderr.write('usage: node tools/schemacheck/ecma.mjs DUMP...\n');
    process.exit(2);
}
let count = 0;
let refused = 0;
for (const file of files) {
    for (const tool of JSON.parse(readFileSync(file, 'utf8')).tools) {
        for (const [where, pattern] of patterns(tool.inputSchema, '')) {
            count++;
            try {
                new RegExp(pattern, 'u');
            } catch (e) {
                refused++;
                process.stderr.write(`${tool.source} ${tool.name}: ${where} ${JSON.stringify(pattern)}: ECMAScript refuses it: ${e.message}\n`);
            }
        }
    }
}
if (count === 0) {
    process.stderr.write('ecma.mjs: no pattern in the dumps: nothing was checked\n');
    process.exit(1);
}
if (refused > 0) process.exit(1);
process.stdout.write(`ecma.mjs: ${count} patterns, every one compiles as ECMAScript (u)\n`);
