// Prints, as JSON on standard output, every tool the Claude driver's MCP server lists with every binding on: what Claude
// is told, as the SDK turns each tool's zod shape into its JSON Schema. tools/schemacheck checks each schema against
// what every harness accepts (docs/ci-tiers.md "Tool schemas"). Nothing is called, started or reached: the server is
// listed over an in-memory transport, and every context it would read is a stand-in that is never asked.
//
//   node dist/test/dump-tools.js > claude-tools.json

import { listedTools } from '../src/tool-check.js';

const tools = await listedTools();
process.stdout.write(JSON.stringify({ tools: tools.map((t) => ({ source: 'claude', ...t })) }, null, 1) + '\n');
