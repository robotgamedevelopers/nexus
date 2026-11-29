import {callHelper} from './tool-helper.js';
import {tool} from '@anthropic-ai/claude-agent-sdk';
import {z} from 'zod';

export function roadmapTool(getHelper: () => string | undefined) {
    return tool('nexus_roadmap', 'Generate an example roadmap, render Markdown, or check the supplied page for drift. Supply document contents. Save rendered Markdown with your project file tools.', {
        action: z.enum(['example', 'render', 'check', 'help', 'version']),
        topic: z.enum(['example', 'render', 'check', 'form']).optional().describe('Optional help topic'),
        data: z.string().optional().describe('Contents of roadmap.sexp for render or check'),
        page: z.string().optional().describe('Existing Markdown page, including hand-written prose'),
        source: z.string().optional().describe('Relative link from the Markdown page to the source data'),
        evidence: z.record(z.string(), z.string()).optional().describe('Evidence filenames mapped to their contents, applied in filename order'),
    }, async args => {
        const helper = getHelper();
        if (!helper) return {isError: true, content: [{type: 'text' as const, text: 'This server has no roadmap helper'}]};
        return callHelper(helper, args);
    });
}
