#!/usr/bin/env node
// nexus-claude-driver: nexus-server's driver for Claude (docs/driver-protocol.md), on the Claude Agent SDK.
//
//   node dist/src/main.js --account <name> --claude <path> --cwd <dir> [--resume <session id>] [--limit cwd [--keep-out <dir>]...]
//                         [--model <model>] [--effort <level>] [--setting-sources <user,project,local>]
//                         [--account-email <email> --verified-helper <path> --auth-claude <path>] [--check]
//
// --claude names the person's own Claude Code, the one Claude it runs (claude.ts); without it (a drivers file from before
// setup named it) the driver runs the server's configured claude, else the one on the PATH or where its installers put
// it. The driver installs none, and refuses to start with none, or with one that does not run or is older than the
// version nexus measured its walls on.
//
// With --check the driver does what a start does that reaches no model, network service or shared file, writes
// `ready` or the error naming the step that failed, and exits (check.ts): no proxy, no listener, no file, no query.
//
// The server supplies the expected email and credential broker for verified accounts. The broker verifies
// or refreshes the private grant before a prompt. Unconfigured legacy accounts use their setup token.
// The SDK receives only the access token via a descriptor and its own isolated state as CLAUDE_CONFIG_DIR.
// The driver checks the SDK's billing and credential source before handing it a prompt.

import { mkdtempSync, rmSync } from 'node:fs';
import { homedir, tmpdir } from 'node:os';
import { join } from 'node:path';
import { query } from '@anthropic-ai/claude-agent-sdk';

import type { Account } from './account.js';
import { modelAfterStart, sdkModel, startModel, withSdkModels } from './catalog.js';
import { catalogAccount, readAccountCatalog, refreshGeneration, sessionModel } from './discovery.js';
import { parseArguments, kSecretMcpToolName, kSecretToolName, nexusMcpServer, type Harness, type HarnessStart } from './driver.js';
import { brokerTmps, cacheEnv, claudeTmpOf, harnessEnv, makeClaudeTmp, scrub, withoutCredentials } from './env.js';
import { kDefaultMaxSubagents, withSubagentLimit } from './subagents.js';
import { checkProjectSettings } from './project-settings.js';
import { runProcess } from './run.js';
import { realHomeFs, realToolsSystem, sandboxHomeFiles, sandboxTools } from './tools.js';
import { gitGuardPath, guardedGitEnv, hardenedGitEnv, isExecutableFile, kDriverDir, pinnedGit, rootHooks, wallOptions, spawnWithToken } from './wall.js';
import { sendName } from './bus-sender.js';
import { busListener } from './bus-listener.js';
import { workRoutes } from './work-routes.js';
import { gitExtraGrant, gitGrant, gitHostGrant, gitRoutes } from './git-grant.js';
import { Egress } from './egress.js';
import { runCheck } from './check.js';
import { withMemory } from './memory.js';
import { busHookLine, kPeerLine } from './startup-text.js';

const { env, removed } = scrub(process.env);
// Claude's process gets only `env`; the removed names also leave this process's own environment.
for (const name of removed) {
    Reflect.deleteProperty(process.env, name);
}
env['CLAUDE_AGENT_SDK_CLIENT_APP'] = 'nexus-claude-driver/0.1.0';
// On Linux and WSL2 the sandbox's bwrap and socat are nexus's own, put first on Claude's PATH (tools.ts), with the
// AppArmor profile nexus's bwrap needs on Ubuntu 24.04 and later loaded once through passwordless sudo; when they
// cannot run here the driver refuses to start rather than run the AI without its sandbox.
let egressPort = 0;
let setup: {cause: string; fix: string} | undefined;
const startupArgs = parseArguments(process.argv.slice(2));
// Known before the arguments are checked, so that a check's refusal of its own arguments is a check's.
const checking = process.argv.slice(2).includes('--check');
if (!('noSandbox' in startupArgs && startupArgs.noSandbox)) {
    const tools = sandboxTools(process.platform, env, realToolsSystem, checking);
    if ('path' in tools && tools.path !== undefined) {
        env['PATH'] = tools.path;
    }
    if ('did' in tools) {
        process.stderr.write(`nexus-claude-driver: ${tools.did}\n`);
    }
    // Why the AI's sandbox cannot be set up here, if it cannot: the start is refused with it (run.ts prepare), in the
    // protocol's lines, never with a stack trace and never with the AI run unwalled.
    setup = 'cause' in tools ? tools : undefined;
    // On Linux every bash and git command in the sandbox fails without ~/.bashrc and ~/.gitconfig: made empty if missing.
    const home = sandboxHomeFiles(process.platform, process.env['HOME'] ?? '', realHomeFs, checking);
    if ('cause' in home) {
        setup ??= home;
    } else {
        for (const made of home.made) {
            process.stderr.write(checking ? `nexus-claude-driver: ${made} is missing; a start makes it, empty\n`
                : `nexus-claude-driver: made ${made}, empty: the sandbox's shell and git need it to exist\n`);
        }
    }
    // ssh on Claude's PATH goes through the sandbox's proxy, so `ssh host` reaches the fleet (bin/ssh).
    env['PATH'] = `${kDriverDir}/bin:${env['PATH'] ?? '/usr/bin:/bin'}`;
    // The AI's commands reach the network only through this proxy, which refuses this machine's own addresses (egress.ts).

    try {
        if (!checking) egressPort = await new Egress().listen();
    } catch (e) {
        setup ??= { cause: `the proxy for the AI's commands cannot listen on 127.0.0.1 (${e instanceof Error ? e.message : String(e)})`,
            fix: 'free a port on 127.0.0.1 for this user (a firewall or a sandbox around nexus-server may forbid listening)' };
    }
}

// The git the guard runs (wall.ts kGitGuardDir), pinned once at the start from fixed places, never from PATH. None
// found: the guard refuses every git, saying so.
const realGit = pinnedGit(process.platform, isExecutableFile);
if (realGit === undefined && !checking) {
    process.stderr.write('nexus-claude-driver: no git found in the places nexus pins it from (wall.ts kGitPlaces): git is refused to the AI and its harness\n');
}

let grant: ReturnType<typeof gitGrant> | undefined;
// The extra routes' grant (--git-host with repositories), beside the home's: its own two sockets.
let extraGrant: ReturnType<typeof gitExtraGrant> | undefined;
const configuredRoutes = env['NEXUS_WORK_ROUTES'];
delete env['NEXUS_WORK_ROUTES'];
let work: ReturnType<typeof workRoutes> | undefined;
let busSocket: string | undefined;
let ownTmp: string | undefined;
/** This driver's own temporary directory, under the login's, made once and removed when the driver exits. */
function aiTmp(): string {
    if (ownTmp === undefined) {
        const made = mkdtempSync(join(tmpdir(), 'nexus-ai-'));
        ownTmp = made;
        process.on('exit', () => { rmSync(made, { recursive: true, force: true }); });
    }
    return ownTmp;
}
function startHarness(start: HarnessStart, account: Account): Harness {
    const projectSettings = checkProjectSettings(start.cwd, start.settingSources);
    const routes = gitRoutes(start.gitHosts ?? []);
    if (routes.home) grant ??= gitHostGrant(routes.home, env);
    if (start.gitRemote) grant ??= gitGrant(start.gitRemote, env);
    if (routes.extras.length > 0) extraGrant ??= gitExtraGrant(routes, grant?.env ?? env);
    // Claude's own temporary directory, made private before the wall names it (env.ts claudeTmpOf).
    if (!start.noSandbox) makeClaudeTmp(claudeTmpOf(env['TMPDIR'] ?? tmpdir()));
    const wall = start.noSandbox ? undefined : wallOptions(account, process.env['HOME'] ?? '', start.cwd, (data) => process.stderr.write(data),
        egressPort, env, {hook: true, projectSettings}, start.limited, start.keepsOut, start.writeDirs, start.readDirs, start.memoryDir, start.claudePath);
    if ((grant || extraGrant) && wall?.sandbox.network) {
        Object.assign(wall.sandbox.network, {allowUnixSockets: [...(grant?.sockets ?? []), ...(extraGrant?.sockets ?? [])]});
        wall.sandbox.filesystem?.allowRead?.push(join(kDriverDir, 'bin/git-remote-nexusgit'));
    }
    let childEnv = {...(extraGrant?.env ?? grant?.env ?? env)};
    if (configuredRoutes && start.limited && wall?.sandbox.network) {
        work ??= workRoutes(configuredRoutes, childEnv, start.busSender, kDriverDir);
        childEnv = {...work.env};
        wall.sandbox.network.allowUnixSockets = [...(wall.sandbox.network.allowUnixSockets ?? []), ...work.sockets];
        wall.sandbox.filesystem?.allowRead?.push(work.bin, join(kDriverDir, 'bin/git-remote-nexusgit'));
    }
    if (start.noSandbox && configuredRoutes) {
        const routes = JSON.parse(configuredRoutes) as {ghConfig: string; githubAlias: string; repository: string};
        childEnv['GH_CONFIG_DIR'] = routes.ghConfig;
        // After the git settings the environment already gives: the launcher's push guard among them (nexus_policy).
        const i = Number(childEnv['GIT_CONFIG_COUNT'] ?? 0);
        if (!Number.isSafeInteger(i) || i < 0) throw new Error('Invalid Git config count');
        childEnv['GIT_CONFIG_COUNT'] = String(i + 1);
        childEnv['GIT_CONFIG_KEY_' + String(i)] = 'url.git@' + routes.githubAlias + ':' + routes.repository + '.git.insteadOf';
        childEnv['GIT_CONFIG_VALUE_' + String(i)] = 'git@github.com:' + routes.repository + '.git';
    }
    // Git outside the sandbox and in it takes no command from a repository's own files (wall.ts kGitHardening).
    if (wall) childEnv = hardenedGitEnv(childEnv);
    // And every git the harness runs, outside the sandbox or in it, goes through the guard (wall.ts kGitGuardDir).
    // git itself runs with a PATH of what the AI cannot write (gitGuardPath): no planted git-<command> or helper.
    if (wall) {
        const fsWall = wall.sandbox.filesystem;
        childEnv = guardedGitEnv(childEnv, realGit, gitGuardPath(childEnv['PATH'] ?? '/usr/bin:/bin',
            [...(fsWall?.allowWrite ?? []), aiTmp()], fsWall?.denyWrite ?? []));
    }
    // A walled AI's temporary files and caches go to its own temporary directory, which the wall writes: no tool
    // reaches for a cache outside the allow-list (env.ts cacheEnv).
    if (wall) childEnv = cacheEnv(childEnv, aiTmp());
    // A walled AI's commands get none of the credentials in nexus-server's environment (env.ts isCredentialVariable).
    if (wall) {
        const kept = withoutCredentials(childEnv);
        childEnv = kept.env;
        if (kept.removed.length > 0) {
            process.stderr.write(`nexus-claude-driver: kept from the AI's commands: ${kept.removed.join(' ')}\n`);
        }
    }
    const instructions = [start.startupContext];
    if (start.busListener && wall?.sandbox.network) {
        const [ai, address] = start.busListener.split('@');
        if (!ai || !address) throw new Error('Missing message bus grant fields');
        busSocket ??= busListener(ai, address);
        const sockets = wall.sandbox.network.allowUnixSockets ?? [];
        wall.sandbox.network.allowUnixSockets = [...sockets, busSocket];
        const bin = join(kDriverDir, 'bin/bus');
        wall.sandbox.filesystem?.allowRead?.push(bin);
        Object.assign(childEnv, {PATH: bin + ':' + (childEnv['PATH'] ?? '/usr/bin:/bin'), NEXUS_BUS_AI: ai,
            NEXUS_BUS_LISTENER: busSocket});
        instructions.push(busHookLine(join(bin, 'nova-bus'), ai));
    }
    if (start.sendMail || start.busSender) instructions.push(kPeerLine);
    const startupContext = instructions.filter(Boolean).join('\n');
    // On Claude's default, the catalog's first model as it was last read, given at the start (catalog.ts).
    const directory = process.env['NEXUS_CATALOG_DIR'] ?? join(homedir(), '.nexus', 'server', 'catalogs');
    const captured = refreshGeneration(directory);
    const catalogFolder = catalogAccount(directory, account.name);
    const model = startModel(start.model, readAccountCatalog(catalogFolder));
    // What Claude is given: the SDK value the catalog maps the name to ("fable" is "claude-fable-5-2[1m]"), else the name.
    const harnessModel = model === undefined ? undefined : sdkModel(model, readAccountCatalog(catalogFolder));
    const memorySettings = withMemory(wall?.settings, start.memoryDir, start.noMemory === true);
    const baseBroker = start.broker;
    const tmps = wall && baseBroker ? brokerTmps(env['TMPDIR'] ?? tmpdir(), aiTmp()) : undefined;
    const mcpStart: HarnessStart = tmps && baseBroker
        ? { ...start, broker: () => { const c = baseBroker(); return c ? { ...c, tmp: tmps } : undefined; } }
        : start;
    const stream = query({
        prompt: start.prompts,
        options: {
            cwd: start.cwd,
            ...(!startupContext ? {} : {
                systemPrompt: { type: 'preset', preset: 'claude_code', append: startupContext },
            }),
            // The whole environment the harness gets (it replaces, not merges): the scrubbed one, with the account's
            // directory. The token is not in it: the wall's spawn hands it over on a descriptor.
            // With the sub-agents it runs at once (ais.json max_subagents; subagents.ts).
            env: withSubagentLimit(harnessEnv(childEnv, account), start.maxSubagents ?? kDefaultMaxSubagents),
            ...(start.sessionId === undefined ? {} : { sessionId: start.sessionId }),
            ...(start.resume === undefined ? {} : { resume: start.resume }),
            ...(harnessModel === undefined ? {} : { model: harnessModel }),
            ...(start.effort === undefined ? {} : { effort: start.effort }),
            ...(start.claudePath === undefined ? {} : { pathToClaudeCodeExecutable: start.claudePath }),
            // No settings files, and so no hooks and no apiKeyHelper, unless the drivers file asks for them.
            settingSources: start.settingSources,
            // nexus is for people who trust their AIs: no permission prompts, and the calls that still ask are allowed.
            // The guard is the wall: the sandbox every shell command runs in, the deny rules and the hook (wall.ts).
            permissionMode: 'bypassPermissions',
            allowDangerouslySkipPermissions: true,
            canUseTool: (_name, input) => Promise.resolve({ behavior: 'allow', updatedInput: input }),
            includePartialMessages: true,
            mcpServers: { nexus: nexusMcpServer(mcpStart) },
            toolAliases: {
                [kSecretToolName]: kSecretMcpToolName,
                ...(start.roadmap ? {nexus_roadmap: 'mcp__nexus__nexus_roadmap'} : {}),
                ...(start.toolkit ? {nexus_tools: 'mcp__nexus__nexus_tools'} : {}),
                ...(start.nova ? {nexus_fleet: 'mcp__nexus__nexus_fleet', nexus_sandbox: 'mcp__nexus__nexus_sandbox', nexus_go_cache_clean: 'mcp__nexus__nexus_go_cache_clean'} : {}),
                ...(start.reserve ? {nexus_reserve: 'mcp__nexus__nexus_reserve'} : {}),
                ...(start.broker ? {nexus_github: 'mcp__nexus__nexus_github', nexus_ssh: 'mcp__nexus__nexus_ssh'} : {}),
                ...(start.queryBus ? {nexus_bus_status: 'mcp__nexus__nexus_bus_status'} : {}),
                ...(start.health ? {nexus_health: 'mcp__nexus__nexus_health'} : {}),
                ...(start.fleetConfig ? {nexus_config: 'mcp__nexus__nexus_config'} : {}),
                ...(start.sprint ? {nexus_sprint: 'mcp__nexus__nexus_sprint'} : {}),
                ...(start.vault ? {nexus_secrets: 'mcp__nexus__nexus_secrets'} : {}),
                ...(start.cairn ? {nexus_cairn: 'mcp__nexus__nexus_cairn'} : {}),
                ...(start.house ? {nexus_source: 'mcp__nexus__nexus_source', nexus_rough_edge: 'mcp__nexus__nexus_rough_edge', nexus_asked: 'mcp__nexus__nexus_asked', nexus_ui: 'mcp__nexus__nexus_ui', nexus_version: 'mcp__nexus__nexus_version', nexus_discord: 'mcp__nexus__nexus_discord'} : {}),
                ...(start.bsky ? {nexus_bsky: 'mcp__nexus__nexus_bsky'} : {}),
                ...(start.mail ? {nexus_mail: 'mcp__nexus__nexus_mail'} : {}),
                ...(start.sendMail || start.busSender ? {[sendName]: `mcp__nexus__${sendName}`} : {}),
            },
            // A limited AI (--limit cwd) reads and writes only its directory (wall.ts limitOf).
            // An AI with no sandbox (the admin mark) still has the root rule's hook (roots.ts): nothing it runs acts on /.
            ...(wall ?? {sandbox: {enabled: false}, hooks: rootHooks(start.cwd, process.env['HOME'] ?? ''),
                spawnClaudeCodeProcess: spawnWithToken(account.token, data => process.stderr.write(data))}),
            // The AI's own memory, whatever the account (memory.ts): Claude's auto-memory directory, in the flag
            // settings. Without it Claude keeps memory per account and per directory.
            ...(memorySettings === undefined ? {} : { settings: memorySettings }),
        },
    });
    const refreshCatalog = () => sessionModel(directory, account.name, captured, () => stream.supportedModels()).then(async first => {
        const after = modelAfterStart(start.model, model, first === undefined ? [] : [first]);
        if (after !== undefined) await stream.setModel(after);
    }).catch(() => process.stderr.write('Claude model discovery did not update the nexus catalog.\n'));
    return Object.assign(withSdkModels(stream, () => readAccountCatalog(catalogFolder)), {refreshCatalog});
}

if (checking) {
    runCheck(setup);
} else {
    runProcess(startHarness, removed, undefined, undefined, setup);
}
