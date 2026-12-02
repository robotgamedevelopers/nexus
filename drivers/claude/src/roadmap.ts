import {callHelper} from './tool-helper.js';
import {tool} from '@anthropic-ai/claude-agent-sdk';
import {z} from 'zod';

/** `getProject`: the AI's project directory, the root dataPath and pagePath are read and written under
 * (tools/roadmap paths.go). Without one the helper refuses a path and asks for contents. */
export function roadmapTool(getHelper: () => string | undefined, getProject?: () => string | undefined) {
    return tool('nexus_roadmap', 'Generate an example roadmap, render Markdown, or check a page for drift. Give each document as contents (data, page) or by its path in your project (dataPath, pagePath, relative to it): render with pagePath writes the page there; otherwise save rendered Markdown with your project file tools.', {
        action: z.enum(['example', 'render', 'check', 'help', 'version']),
        topic: z.enum(['example', 'render', 'check', 'form']).optional().describe('Optional help topic'),
        data: z.string().optional().describe('Contents of roadmap.sexp for render or check'),
        page: z.string().optional().describe('Existing Markdown page, including hand-written prose'),
        dataPath: z.string().optional().describe("The roadmap data's path in your project, e.g. docs/roadmap.sexp, in place of data"),
        pagePath: z.string().optional().describe("The page's path in your project, e.g. ROADMAP.md, in place of page; render writes it"),
        source: z.string().optional().describe('Relative link from the Markdown page to the source data'),
        evidence: z.record(z.string(), z.string()).optional().describe('Evidence filenames mapped to their contents, applied in filename order'),
    }, async args => {
        const helper = getHelper();
        if (!helper) return {isError: true, content: [{type: 'text' as const, text: 'This server has no roadmap helper'}]};
        const project = getProject?.();
        return callHelper(helper, args, ...(project ? [project] : []));
    });
}
