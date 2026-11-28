// Exercise the SDK MCP transport in the installed bundle, independently of any conversation.
import assert from 'node:assert/strict';
import path from 'node:path';
import {pathToFileURL} from 'node:url';

const tree = path.resolve(process.argv[2]);
const load = name => import(pathToFileURL(path.join(tree, 'drivers/claude', name)).href);
const {Client} = await load('node_modules/@modelcontextprotocol/sdk/dist/esm/client/index.js');
const {InMemoryTransport} = await load('node_modules/@modelcontextprotocol/sdk/dist/esm/inMemory.js');
const {secretMcpServer} = await load('dist/src/driver.js');
const helper = name => path.join(tree, 'bin', 'nexus-' + name);
const {instance} = secretMcpServer(async () => 'unused', undefined, undefined, undefined,
    () => helper('roadmap'), undefined, undefined, () => helper('tools'));
const client = new Client({name:'package-check',version:'1'});
const [a,b] = InMemoryTransport.createLinkedPair();
await instance.connect(b);
await client.connect(a);
try {
    const names = (await client.listTools()).tools.map(tool => tool.name);
    assert.ok(names.includes('nexus_tools'));
    const call = async (name,args) => {
        const result = await client.callTool({name,arguments:args});
        assert.ok(!result.isError,result.content[0].text);
        return result.content[0].text;
    };
    assert.match(await call('nexus_tools',{action:'catalog',tool:'reserve',name:'set'}),/reserve\.set/);
    assert.match(await call('nexus_tools',{action:'schema',tool:'config'}),/CREATE/);
    assert.match(await call('nexus_roadmap',{action:'help'}),/render/);
} finally { await client.close(); await instance.close(); }
console.log('Installed Claude SDK MCP catalog, schema and roadmap passed.');
