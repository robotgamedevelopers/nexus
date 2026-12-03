import {tool} from '@anthropic-ai/claude-agent-sdk';
import {served} from './served.js';
import {callHelper} from './tool-helper.js';

export function toolkitTool(getHelper: () => string | undefined) {
    return tool(...served('nexus_tools'), async args => {
        const helper = getHelper();
        if (!helper) return {isError: true, content: [{type: 'text' as const, text: 'Toolkit unavailable'}]};
        return callHelper('nexus_tools', helper, args);
    });
}
