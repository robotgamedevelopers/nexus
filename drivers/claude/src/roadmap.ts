import {callHelper} from './tool-helper.js';
import {tool} from '@anthropic-ai/claude-agent-sdk';
import {served} from './served.js';

/** `getProject`: the AI's project directory, the root dataPath and pagePath are read and written under
 * (tools/roadmap paths.go). Without one the helper refuses a path and asks for contents. */
export function roadmapTool(getHelper: () => string | undefined, getProject?: () => string | undefined) {
    return tool(...served('nexus_roadmap'), async args => {
        const helper = getHelper();
        if (!helper) return {isError: true, content: [{type: 'text' as const, text: 'This server has no roadmap helper'}]};
        const project = getProject?.();
        return callHelper('nexus_roadmap', helper, args, ...(project ? [project] : []));
    });
}
