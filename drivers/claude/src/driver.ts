// The Claude driver's logic: the driver protocol (docs/driver-protocol.md) on one side, one Claude Agent SDK query in
// streaming input mode on the other. Everything outside the process (the SDK's query, standard output, the exit) comes
// in through a Host, so the unit tests run it against a scripted query with no process, clock or network.
//
// A turn: the server's `send` becomes one user message pushed into the query; the query's stream events become `text`
// and `text-end`, its tool_use blocks `tool`, and its `result` the turn's `done`. A `stop` interrupts the query, whose
// `result` then closes the turn as stopped; the next prompt is pushed only once the interrupt has answered, so an
// interrupt can never land in a later turn. Model and effort changes wait for the next `send` and are applied before
// its prompt is pushed, so a turn never changes model halfway.
//
// Subscription only. The harness runs with no API-key variables (env.ts), no settings files unless asked
// (--setting-sources), and is checked before any prompt reaches it: accountInfo() must name a first-party subscription
// and no API key; and every `init` must say apiKeySource "none". Each refusal is a `no-credential` error with its cause
// and fix, then the driver exits.
//
// Paid extra usage is the account owner's own choice (Glenn, 2026-12-03: "Yes, allow it" and "All accounts should!"):
// a turn that starts drawing on it carries on, never a refusal, and the person is shown nothing of it (Glenn,
// 2026-12-12: "I don't even want to see this in nexus OK?"): one line in the driver's own log per process
// (`extraUsage`). nexus never turns extra usage on and never buys usage (Glenn, 2026-12-03: "Just don't allow
// *buying it* from inside nexus OK").
//
// The turn's state machine (the credential check, the push, stop and interrupt, settings, a lost --resume id, the
// refusals) is models/ClaudeDriver.tla. Each step below that the model names is recorded through Host.step, and the
// model job checks the traces of the unit tests and of test/walk.ts against it (models/ClaudeDriverTrace.tla).

import type { VerifiedLogin } from './verified.js';
import { randomUUID } from 'node:crypto';
import { namesIncoming, promptImages, promptText, type ImageBlock, type ImageFiles, type ImageScaler, type PromptImages } from './images.js';
import { readFileSync } from 'node:fs';
import { childChoiceLine } from './startup-text.js';
import { isAbsolute } from 'node:path';
import { hasWildcard } from './wall.js';
import { resetFromText } from './reset_text.js';
import { networkSign } from './reach.js';
import { gitRoutes } from './git-grant.js';

import type {
    AccountInfo,
    EffortLevel,
    McpSdkServerConfigWithInstance,
    Query,
    SDKAssistantMessage,
    SDKMessage,
    SDKResultMessage,
    SDKUserMessage,
    SettingSource,
} from '@anthropic-ai/claude-agent-sdk';
import { createSdkMcpServer, tool } from '@anthropic-ai/claude-agent-sdk';
import { kTimerMaxMs, served, servedTimeout } from './served.js';
import { cairnTool } from './cairn.js';
import { registryTool } from './registry.js';
import { vaultTool, type VaultContext } from './vault.js';
import { configTool, type ConfigContext } from './config.js';
import { reserveTool, type ReserveContext } from './reserve.js';
import type { SessionToolContext } from './tool-helper.js';
import { toolkitTool } from './toolkit.js';
import { novaTools, type NovaContext } from './nova.js';
import { brokerTools, JobSweeper, jobEnded, sshLogins, sweepSshJobs, type BrokerContext } from './broker.js';
import { roadmapTool } from './roadmap.js';
import { capped, type Spill, spillFor } from './result-cap.js';
import { sprintTool, type SprintContext } from './sprint.js';
import { houseTools, offerHouse, type HouseBinding, type HouseFields, type HouseServer } from './house.js';
import { bskyTool, offerBsky, type BskyBinding, type BskyFields } from './bsky.js';
import { mailTool, offerMail, type MailBinding, type MailFields } from './mail.js';
import { healthText, healthTool, type HealthBus, type MeterQuota, type MeterSnapshot, type MeterTokens } from './health.js';
import { toolLinkNote, toolsBack } from './tool-link.js';
import { wakePrompt } from './wake.js';
import { runningReadout } from './slots.js';
import { runningWorkflowAgents, workflowLabel, type WorkflowAgent } from './workflows.js';
import type { SessionTitle } from './session-title.js';
import { kDefaultMaxSubagents, kMostMaxSubagents, parseMaxSubagents } from './subagents.js';
import { nativeBusStatus, type BusStatus, busSendTool, ledgerTools, type LedgerArgs, type LedgerAsk, nativeBusTool, type NativeSend, type PeerMessage } from './bus-sender.js';

import { isAccountName, kTokenFile } from './account.js';
import {
    cut,
    decodeServerLine,
    encode,
    isSecretWhy,
    isSessionId,
    kProtocolVersion,
    LineReader,
    oneLine,
    programLabel,
    whole,
    type Billing,
    type BusQueryArgs,
    type DriverMessage,
    type ErrorCode,
    type SecretAnswer,
    type Settings,
    type Usage,
} from './protocol.js';

/** What the driver uses of the SDK's Query. */
export type Harness = Pick<Query, 'interrupt' | 'setModel' | 'applyFlagSettings' | 'accountInfo' | 'close'> &
    Partial<Pick<Query, 'usage_EXPERIMENTAL_MAY_CHANGE_DO_NOT_RELY_ON_THIS_API_YET' | 'stopTask' | 'mcpServerStatus' | 'reconnectMcpServer'>> & AsyncIterable<SDKMessage> & {refreshCatalog?: () => Promise<unknown>};

/** How a harness is started: a new session (`sessionId`) or a resumed one (`resume`). */
export interface HarnessStart {
    prompts: AsyncIterable<SDKUserMessage>;
    cwd: string;
    sessionId?: string;
    resume?: string;
    model?: string;
    effort?: EffortLevel;
    startupContext?: string;
    settingSources: SettingSource[];
    claudePath?: string;
    limited: boolean;                   // the AI is limited to `cwd` (--limit cwd; wall.ts limitOf)
    writeDirs?: string[];
    readDirs?: string[];
    gitRemote?: string;
    /** Routes to second git hosts of the server's closed list, as the launcher gave them, once each: the home's and any
     * extra routes (git-grant.ts gitRoutes). */
    gitHosts?: string[];
    busListener?: string;
    busSender?: string;
    noSandbox?: boolean;
    keepsOut: string[];                 // and kept out of these too (--keep-out <dir>; wall.ts limitOf)
    memoryDir?: string;                 // the AI's own memory, whatever the account (--memory-dir; memory.ts)
    noMemory?: boolean;                 // memory off for the AI: Claude neither reads nor writes one (--no-memory)
    maxSubagents?: number;              // the sub-agents it runs at once (--max-subagents; subagents.ts); absent, the default
    cairn?:() => SessionToolContext | undefined;
    vault?: () => VaultContext | undefined;
    fleetConfig?: () => ReserveContext | undefined;
    sprint?: () => SprintContext | undefined;
    reserve?: () => ReserveContext | undefined;
    toolkit?: () => string | undefined;
    nova?: () => NovaContext | undefined;
    roadmap?: () => string | undefined;
    sendMail?: NativeSend;
    queryBus?: BusStatus;
    ledger?: LedgerAsk;
    supportsNativeMail?: () => boolean;
    house?: HouseBinding;               // nexus_source, nexus_rough_edge and nexus_asked (house.ts)
    bsky?: BskyBinding;                 // nexus_bsky (bsky.ts)
    mail?: MailBinding;                 // nexus_mail (mail.ts, roadmap t-v1-mail-min)
    askSecret: (account: string, what: string, why: string) => Promise<string>;
    askVaultSecret?: (name: string) => Promise<string>;
    broker?: () => BrokerContext | undefined;   // nexus_github and nexus_ssh, for a walled AI (broker.ts)
    health?: () => Promise<string>;     // nexus_health's answer (health.ts, Driver.health)
}

/** Model and effort changes; an absent field is no change (in `inUse`, the value the driver was started with). */
export interface Changes {
    model?: string;                     // '' is Claude's default
    effort?: EffortLevel;
}

/** The driver's state as models/ClaudeDriver.tla names it, recorded after each of its steps for the trace check. */
export interface DriverState {
    phase: 'checking' | 'ready' | 'ended';
    resume: 'given' | 'none';           // the query has yet to answer its --resume id
    open: number;                       // the open turn, 0 for none
    stage: 'none' | 'waiting' | 'applying' | 'pushed' | 'taken';
    stopping: boolean;
    textOpen: boolean;
    failure: 'none' | 'harness' | 'unreachable' | 'no-credential' | 'rate-limit' | 'usage-limit' | 'model-limit';
    interrupting: number;               // the turn whose interrupt has not answered yet, 0 for none
    pending: Changes;                   // settings for the next send
    carry: Changes;                     // the open turn's settings, not yet applied
    inUse: Changes;                     // the settings the harness runs with
    last: number;                       // the last turn sent
    secrets: boolean;                   // the server offered "secrets" before the first send
    asking: number;                     // the open ask-secret number, 0 for none
    asks: number;                       // the last ask-secret number minted
    bus: boolean;                       // the server echoed "native-bus" before the first send
    own: 'none' | 'wake' | 'first';     // the open turn runs a turn Claude began itself (Turn.own)
    woke: boolean;                      // a wake was written, and Claude's own turn is held for the next send
}

/** What a recorded step was given: a turn, an ask, settings, or what kind of result or failure. */
export interface StepArgs {
    turn?: number;
    ask?: number;
    changes?: Changes;
    kind?: 'ok' | 'error' | 'lost' | 'wake' | 'first';
    code?: DriverState['failure'];
    rejectedLimit?: Turn['rejectedLimit'];
}

/** The world outside the driver. */
export interface Host {
    write(line: string): void;          // one protocol line to standard output
    log(text: string): void;            // a line to standard error
    exit(code: number): void;           // end the process (after what was written reaches the server)
    startHarness(start: HarnessStart): Harness;
    newSessionId(): string;
    refreshCredential?(): Promise<'same' | 'changed' | 'sign-in' | 'unavailable'>;
    /** Where a prompt's pasted images are read from (images.ts); absent: the real files. */
    files?: ImageFiles;
    /** What scales a pasted image down to fit (images.ts); absent: the machine's tool, then the TypeScript one. */
    scaler?: ImageScaler;
    /** A step of the turn's state machine and the state after it (models/ClaudeDriver.tla); only tests listen. */
    step?(op: string, args: StepArgs, state: DriverState): void;
    /** The time now, milliseconds since 1970, to read a reset time Claude names in words (reset_text.ts); absent:
     *  the system clock. */
    now?(): number;
    /** The IANA zone a reset time Claude names with no zone is in; absent: this machine's, as Claude formats it. */
    timeZone?: string;
    /** Claude Code's own name for the session, read from its transcript (session-title.ts); absent: none is said. */
    title?: SessionTitle;
}

export const kEffortLevels: readonly EffortLevel[] = ['low', 'medium', 'high', 'xhigh', 'max'];
const kSettingSources: readonly SettingSource[] = ['user', 'project', 'local'];

export function isEffortLevel(s: string): s is EffortLevel {
    return (kEffortLevels as readonly string[]).includes(s);
}

/** The driver's arguments, or why they cannot be used. */
export interface Arguments {
    account: string;                    // the login: ~/.nexus/server/accounts/<account> (account.ts)
    cwd: string;
    resume?: string;
    model?: string;
    effort?: EffortLevel;
    verified?: VerifiedLogin;
    startupContextFd?: number;
    startupContext?: string;
    primarySession?: boolean;
    settingSources: SettingSource[];
    claudePath?: string;
    limit?: 'cwd';                      // from the server: the AI may read and write only in --cwd
    writeDirs?: string[];
    readDirs?: string[];
    gitRemote?: string;
    /** Routes to second git hosts of the server's closed list, as the launcher gave them, once each: the home's and any
     * extra routes (git-grant.ts gitRoutes). */
    gitHosts?: string[];
    /** Deploy logins the launcher routed for this AI (nexus_ssh action login; broker.ts sshLogins), once each. */
    sshLogins?: string[];
    busListener?: string;
    busSender?: string;
    noSandbox?: boolean;
    keepsOut?: string[];                // from the server, with --limit: more directories it is kept out of (--keep-out)
    check?: boolean;                    // from the server: check that the driver can start, then exit (check.ts)
    memoryDir?: string;                 // from the server: the AI's memory directory, the same on every account (memory.ts)
    noMemory?: boolean;                 // from the server: memory is off for the AI (ais.json "memory": false; memory.ts)
    maxSubagents?: number;              // from the server: the sub-agents it runs at once (ais.json max_subagents; subagents.ts)
}

/** What the driver's hello lists: the limit, peer messaging, steering, settled turns and --check (docs/driver-protocol.md). */
export const kFeatures = ['limit', 'native-bus', 'steer', 'settled', 'check'] as const;

const kUsage = 'the arguments are --cwd <dir>, --resume <session id>, --limit cwd, --keep-out <dir>, --max-subagents <1 to 1024> and --memory-dir <dir> or --no-memory, with --account-email <email>, --verified-helper <path> and --auth-claude <path> for verified accounts (from the server), and from the drivers file '
    + '--account <name> (required), --model <model>, --effort <' + kEffortLevels.join('|') + '>, --setting-sources <user,project,local> and '
    + '--claude <path of the person\'s claude executable> (without it, the server\'s configured claude or the one on the PATH); --check (from the server) checks that the driver can start, and exits';

export function parseArguments(argv: readonly string[]): Arguments | { error: string } {
    const a: Partial<Arguments> & { settingSources: SettingSource[]; keepsOut: string[] } = { settingSources: [], keepsOut: [] };
    let email, helper, claude;
    for (let i = 0; i < argv.length; i++) {
        const name = argv[i];
        if (name === "--no-sandbox") { a.noSandbox = true; continue; }
        if (name === '--check') { a.check = true; continue; }
        if (name === '--no-memory') {
            if (a.memoryDir !== undefined) return { error: '--no-memory and --memory-dir are both given; the server gives one' };
            a.noMemory = true;
            continue;
        }
        const value = argv[i + 1];
        if (value === undefined || !['--account', '--cwd', '--resume', '--limit', '--write-dir', '--git-remote', '--git-host', '--ssh-login', '--bus-listener', '--bus-sender', '--read-dir', '--keep-out', '--model', '--effort', '--setting-sources', '--claude', '--startup-context-fd', '--primary-context-fd', '--account-email', '--verified-helper', '--auth-claude', '--memory-dir', '--max-subagents'].includes(name ?? '')) {
            return { error: `unknown or incomplete argument ${name ?? ''}; ${kUsage}` };
        }
        i++;
        switch (name) {
            case '--startup-context-fd':
            case '--primary-context-fd': {
                const fd = Number(value);
                if (!/^\d+$/.test(value) || !Number.isSafeInteger(fd) || fd < 3 || a.startupContextFd !== undefined)
                    return { error: 'expected one inherited startup context descriptor (3 or greater)' };
                a.startupContextFd = fd;
                if (name === '--primary-context-fd') a.primarySession = true;
                break;
            }
            case '--account-email':
                if (email !== undefined || !value || Buffer.byteLength(value) > 254 || /[\s\p{Cc}]/u.test(value))
                    return { error: 'expected one configured email for the selected account' };
                email = value;
                break;
            case '--verified-helper':
                if (helper !== undefined || !isAbsolute(value)) return { error: 'expected one absolute verified helper path' };
                helper = value;
                break;
            case '--auth-claude':
                if (claude !== undefined || !isAbsolute(value)) return { error: 'expected one absolute authentication CLI path' };
                claude = value;
                break;
            case '--memory-dir':
                // One directory, absolute, not the root, and nothing the sandbox would read as a pattern.
                if (a.noMemory === true) return { error: '--no-memory and --memory-dir are both given; the server gives one' };
                if (a.memoryDir !== undefined || !isAbsolute(value) || value === '/' || hasWildcard(value)) {
                    return { error: `--memory-dir ${value} is not one absolute directory other than / without wildcard characters` };
                }
                a.memoryDir = value;
                break;
            case '--max-subagents': {
                const n = parseMaxSubagents(value);
                if (n === undefined || a.maxSubagents !== undefined)
                    return { error: `--max-subagents ${value} is not one whole number from 1 to ${kMostMaxSubagents}` };
                a.maxSubagents = n;
                break;
            }
            case '--account': a.account = value; break;
            case '--cwd': a.cwd = value; break;
            case '--resume': a.resume = value; break;
            case '--model': a.model = value; break;
            case '--claude': a.claudePath = value; break;
            case '--limit':
                // The one limit there is: a value this driver does not know is refused, never run unlimited.
                if (value !== 'cwd') {
                    return { error: `--limit ${value} is not a limit this driver knows; the one it knows is --limit cwd` };
                }
                a.limit = value;
                break;
            case '--bus-sender': a.busSender = value; break;
            case '--bus-listener': a.busListener = value; break;
            case '--git-remote': a.gitRemote = value; break;
            case '--git-host': (a.gitHosts ??= []).push(value); break;
            case '--ssh-login': (a.sshLogins ??= []).push(value); break;
            case '--read-dir':
            case '--write-dir':
                if (!isAbsolute(value) || value === '/' || Array.from(value).some(c => c.charCodeAt(0) < 32 || '*?[]'.includes(c))) {
                    return { error: '--write-dir requires an absolute directory without wildcard characters' };
                }
                (name === '--read-dir' ? a.readDirs ??= [] : a.writeDirs ??= []).push(value);
                break;
            case '--keep-out':
                // One more directory a limited AI is kept out of: absolute and not the root, or refused.
                if (!isAbsolute(value) || value === '/' || hasWildcard(value)) {
                    return { error: `--keep-out ${value} is not an absolute directory other than / without wildcard characters` };
                }
                a.keepsOut.push(value);
                break;
            case '--effort':
                if (!isEffortLevel(value)) {
                    return { error: `--effort ${value} is not one of ${kEffortLevels.join(', ')}` };
                }
                a.effort = value;
                break;
            default: {
                const sources = value === '' ? [] : value.split(',');
                for (const s of sources) {
                    if (!(kSettingSources as readonly string[]).includes(s)) {
                        return { error: `--setting-sources names ${s}; it takes a comma-separated list of ${kSettingSources.join(', ')}` };
                    }
                }
                a.settingSources = sources as SettingSource[];
            }
        }
    }
    if (email !== undefined || helper !== undefined || claude !== undefined) {
        if (email === undefined || helper === undefined || claude === undefined)
            return { error: 'verified Claude accounts require --account-email, --verified-helper and --auth-claude together' };
        a.verified = { email, helper, claude };
    }
    if (a.cwd === undefined || a.cwd === '') {
        return { error: `--cwd <dir> is required; ${kUsage}` };
    }
    if (a.account === undefined || a.account === '') {
        return { error: `--account <name> is required: the account's login is ~/.nexus/server/accounts/<name>; ${kUsage}` };
    }
    if (a.noSandbox && (a.limit || a.keepsOut.length || a.gitRemote || a.gitHosts?.length || a.sshLogins?.length || a.writeDirs?.length || a.readDirs?.length))
        return {error: '--no-sandbox conflicts with workspace restrictions'};
    if ((a.gitRemote || a.gitHosts?.length || a.sshLogins?.length || a.busListener || (a.busSender && !a.noSandbox) || a.readDirs?.length) && a.limit !== 'cwd') return {error: 'workspace grants require --limit cwd'};
    if (a.gitHosts?.length) {
        // Read whole here, as the harness's start reads them again: a route that does not read stops the driver with
        // the cause, never a grant broader than the launcher gave (git-grant.ts gitRoutes).
        try { gitRoutes(a.gitHosts); } catch { return {error: '--git-host is not a route the launcher gives (git-grant.ts gitRoutes)'}; }
    }
    if (a.sshLogins?.length) {
        // Read whole here, as the git routes are: one that does not read stops the driver with the cause.
        try { sshLogins(a.sshLogins); } catch { return {error: '--ssh-login is not a route the launcher gives (broker.ts sshLogins)'}; }
    }
    if (a.writeDirs?.length && a.limit !== 'cwd') return { error: '--write-dir requires --limit cwd' };
    if (a.keepsOut.length > 0 && a.limit !== 'cwd') {
        return { error: `--keep-out is for a limited AI, and comes with --limit cwd; ${kUsage}` };
    }
    if (a.resume !== undefined && !isSessionId(a.resume)) {
        return { error: `--resume ${a.resume} is not a session id (1 to 256 printable ASCII characters, no spaces)` };
    }
    const { keepsOut, ...rest } = a;
    return { ...rest, cwd: a.cwd, account: a.account, ...(keepsOut.length === 0 ? {} : { keepsOut }) };
}

/** The user messages pushed into the query, one per turn. */
class Prompts implements AsyncIterable<SDKUserMessage> {
    private pending: SDKUserMessage[] = [];
    private wake: (() => void) | undefined;
    private closed = false;
    private readonly onTake: (m: SDKUserMessage) => void;

    /** `onTake` hears each prompt as the query reads it: from then on it cannot be withdrawn. */
    constructor(onTake: (m: SDKUserMessage) => void) {
        this.onTake = onTake;
    }

    /** Queues a prompt for the query; the message returned is the handle withdraw() takes. A message written into a
     * turn that runs carries a `uuid`, by which Claude reports when it takes it in (command_lifecycle). */
    push(text: string, images: readonly ImageBlock[] = [], uuid?: string): SDKUserMessage {
        const content = images.length === 0 ? text : [{ type: 'text' as const, text }, ...images];
        const m: SDKUserMessage = { type: 'user', message: { role: 'user', content }, parent_tool_use_id: null,
            ...(uuid === undefined ? {} : { uuid: uuid as `${string}-${string}-${string}-${string}-${string}` }) };
        this.pending.push(m);
        this.wake?.();
        return m;
    }

    /** Takes back a prompt the query has not read yet; false when it has (it is then on its way to Claude). */
    withdraw(m: SDKUserMessage): boolean {
        const i = this.pending.indexOf(m);
        if (i === -1) {
            return false;
        }
        this.pending.splice(i, 1);
        return true;
    }

    close(): void {
        this.closed = true;
        this.wake?.();
    }

    async *[Symbol.asyncIterator](): AsyncIterator<SDKUserMessage> {
        for (;;) {
            const next = this.pending.shift();
            if (next !== undefined) {
                this.onTake(next);
                yield next;
                continue;
            }
            if (this.closed) {
                return;
            }
            await new Promise<void>((resolve) => { this.wake = resolve; });
            this.wake = undefined;
        }
    }
}

interface Turn {
    turn: number;
    prompt: string;
    changes: Changes;           // the settings it starts with, until applied (back to pending if it never starts)
    message?: SDKUserMessage;   // its prompt as pushed, until the query reads it
    revertTo?: { model: string | undefined };   // the model before this turn changed it, if it did
    applying: boolean;          // its settings are going to the harness, its prompt next
    pushed: boolean;            // its prompt is in the query
    taken: boolean;             // the query has read its prompt
    stopping: boolean;          // a stop was taken for it
    textOpen: boolean;          // a text block is open
    held: string;               // a high surrogate held back from the last delta, to go with the next
    streamed: Set<string>;      // ids of the API messages whose text arrived as stream events
    rejectedLimit?: 'model-limit' | 'usage-limit' | 'rate-limit';
    rejectedResetsAt?: number;  // when the rejected window resets, Unix seconds, as the rate limit event said
    failure?: Failure;
    // It runs a turn Claude began itself with background agents' results (Driver.held): for the wake it opened for,
    // that turn is all of it; a send that crossed the wake has its own prompt pushed once that turn ends.
    own?: 'wake' | 'first';
    // The messages the server wrote into this turn (steer), oldest first, each until the turn's done.
    steers: Steering[];
}

/**
 * A message written into the open turn (docs/driver-protocol.md, "Steering a turn"). It is pushed into the query as a
 * user message with a uuid once the turn's own prompt is in; Claude takes it in at its next tool boundary, folded into
 * the running turn, or, with none left, runs it right after the turn's result as a run of the same Nexus turn, and
 * says so with a command_lifecycle `started` for that uuid (recorded: test/fixtures/claude-2.1.322-steer-fold.jsonl,
 * -steer-boundary.jsonl). Nothing is stopped for it: the background agents and shells run on.
 */
interface Steering {
    id: number;
    text: string;
    uuid: string;
    message?: SDKUserMessage;   // as pushed, until the query reads it (withdraw() takes it back before then)
    images?: ImageBlock[];      // the images it names, given with it (images.ts)
    preparing?: boolean;        // its images are being read and fitted: neither it nor a later steer is pushed yet
    pushed: boolean;
    taken: boolean;             // Claude took it in (command_lifecycle started, or a user_message_uuids naming it)
}

interface Failure {
    cause: string;
    code: ErrorCode;
    fix: string;
    rateLimited?: boolean;      // the SDK tagged the assistant error rate_limit
    model?: boolean;            // the model cannot be used
    resetsAt?: number;          // a usage limit's reset, Unix seconds, as Claude's own words name it (reset_text.ts)
}

/** The longest text delta written, in UTF-16 units: far inside the line limit whatever the characters. */
const kMaxDelta = 16384;

function isHighSurrogate(c: number): boolean {
    return c >= 0xd800 && c <= 0xdbff;
}

/** How long nexus_health waits for the server's answer to its pending query before it says the bus is not answering
 * (the rpc driver's HEALTH_WAIT). */
const kHealthWaitMs = 5000;

const kFixAgain = 'send the prompt again; if it keeps failing, the driver\'s log (nexus-server\'s standard error) has more';

/** Whether an SDK failure says that the --resume id is not a session it knows. */
export function isSessionNotFound(text: string): boolean {
    return text.includes('No conversation found with session ID');
}

function message(e: unknown): string {
    return e instanceof Error ? e.message : String(e);
}

/** A tool use in one line: what it acts on, from its input. */
export function toolSummary(name: string, input: unknown): string {
    const o = typeof input === 'object' && input !== null ? input as Record<string, unknown> : {};
    if ((name === kSecretToolName || name === kSecretMcpToolName)
        && typeof o['account'] === 'string' && o['account'] !== ''
        && typeof o['what'] === 'string' && o['what'] !== '') {
        const why = typeof o['why'] === 'string' && o['why'] !== '' ? `: ${o['why']}` : '';
        return cut(oneLine(`${o['account']} ${o['what']}${why}`), 200);
    }
    for (const key of ['command', 'file_path', 'notebook_path', 'path', 'pattern', 'url', 'query', 'description', 'prompt']) {
        const v = o[key];
        if (typeof v === 'string' && v !== '') {
            return cut(oneLine(v), 200);
        }
    }
    const json = JSON.stringify(input) as string | undefined;
    return cut(oneLine(json === undefined || json === '{}' ? name : json), 200);
}

export const kSecretToolName = 'nexus_ask_secret';
export const kSecretMcpToolName = `mcp__nexus__${kSecretToolName}`;
/** tools.json's bound: past the server's 10-minute dialog deadline (docs/secrets.md), so the server's timeout answers
 * first. */
export const kSecretToolTimeoutMs = servedTimeout(kSecretToolName) * 1000;

/** How long the SDK's MCP server waits for one of its tools: as long as the SDK can (kTimerMaxMs, about 24.8 days, one
 * JavaScript timer; the harness's own limit), because the AI sets a tool's timeoutSeconds to any length (Glenn,
 * 2026-12-05: "A tool timeout should be whatever length of time you want to set. There doesn't need to be a limit.";
 * roadmap t-fh-own-timeout). Each tool's own deadline (the secret dialog's, a helper's, the AI's timeoutSeconds) answers
 * first; this one is set once per server, so it cannot follow one call's seconds. */
export const kMcpServerTimeoutMs = kTimerMaxMs;

/** The in-process SDK MCP server that gives Claude the nexus_ask_secret(account, what, why) tool (docs/secrets.md). */
export function secretMcpServer(askSecret: HarnessStart['askSecret'], busSender?: string, sendMail?: NativeSend, supportsNativeMail?: () => boolean, roadmap?: () => string | undefined, cairn?: () => SessionToolContext | undefined, reserve?: () => ReserveContext | undefined, toolkit?: () => string | undefined, vault?: () => VaultContext | undefined, fleetConfig?: () => ReserveContext | undefined, queryBus?: BusStatus, sprint?: () => SprintContext | undefined, nova?: () => NovaContext | undefined, broker?: () => BrokerContext | undefined, ledger?: LedgerAsk, house?: HouseBinding, health?: () => Promise<string>, spill?: Spill, bsky?: BskyBinding, mail?: MailBinding, askVaultSecret?: HarnessStart['askVaultSecret']): McpSdkServerConfigWithInstance {
    const mcp = createSdkMcpServer({
        name: 'nexus',
        version: '0.1.0',
        alwaysLoad: true,
        // A tool runs as long as the AI's own timeoutSeconds says; each tool's own deadline answers first.
        timeout: kMcpServerTimeoutMs,
        // Every nexus_* result is held to the answer limit, the whole of a larger one in the AI's work dir (result-cap.ts),
        // so the harness never spills one where the wall hides it.
        tools: [
            ...(toolkit ? [toolkitTool(toolkit)] : []),
            ...(broker ? brokerTools(broker, undefined, ledger) : []),
            ...(nova ? novaTools(nova) : []),
            ...(reserve ? [reserveTool(reserve)] : []),
            ...(cairn ? [cairnTool(cairn)] : []),
            ...(queryBus ? [nativeBusStatus(queryBus)] : []),
            ...(ledger ? ledgerTools(ledger) : []),
            ...(fleetConfig ? [configTool(fleetConfig)] : []),
            ...(sprint ? [sprintTool(sprint)] : []),
            ...(vault ? [vaultTool(vault, askVaultSecret), registryTool(vault)] : []),
            ...(roadmap ? [roadmapTool(roadmap, () => reserve?.()?.project)] : []),
            ...(house ? houseTools(house) : []),
            ...(bsky ? [bskyTool(bsky)] : []),
            ...(mail ? [mailTool(mail)] : []),
            ...(health ? [healthTool(health)] : []),
            ...(sendMail ? [nativeBusTool(sendMail, busSender ? busSendTool(busSender) : undefined, supportsNativeMail)] : busSender ? [busSendTool(busSender)] : []),
            tool(...served(kSecretToolName), async raw => {
                const { account, what, why } = raw as { account: string; what: string; why: string };
                return { content: [{ type: 'text' as const, text: await askSecret(account, what, why) }] };
            }),
        ].map((t) => capped(t, () => spill)),
    });
    if (house) offerHouse(mcp, house);
    if (bsky) offerBsky(mcp, bsky);
    if (mail) offerMail(mcp, mail);
    return mcp;
}

// One Spill per work dir for the driver's life, so its keep count holds across the harness's restarts (result-cap.ts).
const spills = new Map<string, Spill>();
function spillOf(cwd: string): Spill {
    let spill = spills.get(cwd);
    if (spill === undefined) {
        spill = spillFor(cwd);
        spills.set(cwd, spill);
    }
    return spill;
}

/** The MCP server the harness is given (main.ts), with every tool the driver's start binds: the one place it is made,
 * so what the smoke test lists (test/unit/smoke.test.ts) is what Claude is shown. */
export function nexusMcpServer(start: HarnessStart): McpSdkServerConfigWithInstance {
    return secretMcpServer(start.askSecret, start.busSender, start.sendMail, start.supportsNativeMail, start.roadmap,
        start.cairn, start.reserve, start.toolkit, start.vault, start.fleetConfig, start.queryBus, start.sprint, start.nova, start.broker, start.ledger, start.house, start.health,
        spillOf(start.cwd), start.bsky, start.mail, start.askVaultSecret);
}

/** The AI's name in a bus grant (ai@address), or undefined with none. */
function busName(grant: string | undefined): string | undefined {
    const name = grant?.split('@')[0];
    return name === '' ? undefined : name;
}

export class Driver {
    // The counted tasks (child-agents), by task with their run: every agent, and every other task while it runs in the
    // background (a backgrounded shell outlives the turn, and Claude begins a turn of its own when it ends). Ambient
    // tasks never count (models/ClaudeChildAgents.tla).
    private readonly children = new Map<string, string | undefined>();
    // The counted tasks the main thread started that run in the background: their ends reach the AI (a task an agent
    // started reports to that agent).
    private readonly background = new Set<string>();
    private readonly nested = new Set<string>();              // tasks an agent started (parent_task_id)
    private readonly foreground = new Map<string, string | undefined>();   // shells and the like, until backgrounded
    private readonly described = new Map<string, string>();   // each counted task's description, for the wake
    private readonly labels = new Map<string, string>();      // each task's own description, for who (writeChildren)
    // Each counted workflow task (local_workflow): its name, and the agents it runs now, from its task_progress
    // (workflows.ts; re-29452ec5). A workflow running agents is counted as those agents, one each; with none
    // running (between phases, starting, ending) it is counted once, as itself (writeChildren).
    private readonly workflows = new Map<string, {name: string; agents: WorkflowAgent[]}>();
    // Each agent's model, for /agents (writeChildren): by the tool call that started it, the model its Agent call named
    // (an alias, "sonnet"), then the model its own messages say it runs (parent_tool_use_id), which wins; and each task's
    // call. Claude Code reports no sub-agent's effort: each agent's is the one its Agent call named (toolEfforts), which
    // the AI names for every child (startup-text.ts kClaudeChildLine), "" where it named none.
    private readonly toolModels = new Map<string, string>();
    private readonly toolEfforts = new Map<string, string>();
    private readonly taskTools = new Map<string, string>();
    // The tool calls whose input named its own description (a Bash call's `description`): a shell task's label only
    // then, since Claude Code otherwise labels it with the command itself, which friends never read (who): else
    // programLabel, what it is and the name of the program it runs.
    private readonly explicit = new Set<string>();
    // And the descriptions those calls named, for a background task the SDK's level reports before its task_started
    // (background_tasks_changed carries no tool_use_id): a shell's label then only when its call named those words.
    private readonly explicitWords = new Set<string>();
    private finished: string[] = [];             // the agents that ended since the last turn or wake, with results
    private commands = 0;                        // and how many of those are background commands, not agents
    // Claude has results it will give the AI: a background task ended (not stopped) and no request has begun since.
    // Claude folds them into its next request, or, with none to come, begins a turn of its own for them (recorded:
    // test/fixtures/claude-2.1.322-bgshell.jsonl and -bgwake.jsonl).
    private queued = false;
    private claudeTurn = false;                  // Claude runs a turn: from a request's start to the turn's result
    private busy = false;                        // the busy the driver last wrote
    private quelled = false;                     // a turn of Claude's own the person stopped, until its result
    // A compaction Claude Code said it began (status "compacting") and has not said it ended; and whether its
    // compact_boundary came while it ran (docs/compaction.md).
    private compacting = false;
    private compactBoundary = false;
    // A wake was written: the turn Claude began itself, with no Nexus turn open, waits here for the next send.
    private held: SDKMessage[] | undefined;
    // Claude Code's own /goal (docs/goals.md, "Per harness"): the server sends `/goal <condition>` or `/goal clear` as a
    // prompt or a steer, Claude runs it as its command and says what it did as a local_command_output; the driver
    // reports that as a goal line. True from such a prompt until Claude's answer to it, or the turn's end without one.
    private goalAsked = false;
    private readonly host: Host;
    private readonly args: Arguments;
    private readonly reader = new LineReader();
    private harness: Harness | undefined;
    private prompts = new Prompts(() => undefined);
    private generation = 0;
    private replaced: Promise<void> = Promise.resolve();   // settles when the current harness is replaced
    private replace: () => void = () => undefined;
    private ready = false;                       // the credential check passed
    private starting: Promise<void> = Promise.resolve();   // the current harness's credential check
    private ended = false;                       // exiting: nothing more is written
    private chain: Promise<void> = Promise.resolve();
    private lastTurn = 0;
    private open: Turn | undefined;
    private pending: Changes = {};
    private inUse: Changes = {};                 // the settings the harness runs with, beyond the start arguments
    private interrupting = 0;                    // the turn whose interrupt has not answered yet
    private session = '';
    private cost: number | undefined;
    private plan = '';
    private extraUsageSaid = false;              // the log line that the account draws on paid extra usage, once
    private nativeBus = false;
    private busStatus = false;
    private ledger = false;
    // The sweep of the AI's automatic nexus_ssh declarations whose jobs finished (broker.ts JobSweeper): one a driver,
    // through the newest harness's ledger and broker binding.
    private sweepLedger: LedgerAsk | undefined;
    private sweepBroker: (() => BrokerContext | undefined) | undefined;
    private readonly jobSweeper = new JobSweeper(async () => {
        const ledger = this.sweepLedger, broker = this.sweepBroker?.();
        if (!ledger || !broker || !this.ledger) return null;
        return sweepSshJobs(ledger, (host, job) => jobEnded(broker, host, job));
    });
    /** The server repeats timed messages: nexus_bus_send's `every` (docs/notes.md, "Timers"). */
    private repeatWakes = false;
    private reserve: ReserveContext | undefined;
    private cairn: SessionToolContext | undefined;
    private vault: VaultContext | undefined;
    private fleetConfig: ConfigContext | undefined;
    private sprint: SprintContext | undefined;
    private toolPrincipal: string | undefined;    // the server's name for this AI's tool calls (server line)
    private toolkit: string | undefined;
    private nova: NovaContext | undefined;
    private roadmap: string | undefined;
    private mail = new Map<string, (result: {receipt: string; error: string}) => void>();
    private sawServer = false;                   // a server line arrived
    // What the server line named for the house (docs/house.md), and the MCP server to tell when it arrives.
    private house: HouseServer = {house: false};
    private houseChanged: (() => void) | undefined;
    private bskyOffered = false;
    private bskyChanged: (() => void) | undefined;
    private mailFeature = false;
    private mailChanged: (() => void) | undefined;
    private secrets = false;                     // the server line named "secrets"
    private asks = 0;                            // the last ask-secret number minted
    private asking: { ask: number; resolve: (answer: string) => void } | undefined;
    private toolNote: string | undefined;        // the AI's tools dropped and are back: said with the next prompt
    private stoppedNote: string | undefined;     // a new process stopped the old one's work: said with the next prompt
    private toolDrops: [string, string][] = [];  // each time they dropped and came back in this process (nexus_health)
    private meterPriorTokens: TokenCounts = { input: 0, output: 0, cachedRead: 0, cachedWrite: 0 };
    private meterProcessTokens: TokenCounts | undefined;
    private readonly meterTurnMessages = new Map<string, TokenCounts>();
    private meterPriorCost = 0;
    private meterProcessCost: number | undefined;
    private meterContextUsed: number | undefined;
    private meterContextWindow: number | undefined;
    private meterPrimaryModel: string | undefined;
    private readonly meterModelWindows = new Map<string, number>();
    private readonly meterQuota = new Map<string, { minutes: number; usedPercent: number; model?: string | undefined }>();

    constructor(host: Host, args: Arguments) {
        this.host = host;
        this.args = args;
    }

    // ---- The process's life ----

    /** Writes the hello and starts the harness; nothing reaches it before the credential check passes. */
    start(): void {
        this.write({ kind: 'hello', protocol: kProtocolVersion, harness: 'claude', features: [...kFeatures] });
        if (this.args.verified) {
            this.starting = this.refreshCredential().then(() => {
                if (!this.ended) this.launch(this.args.resume);
            });
        } else {
            this.launch(this.args.resume);
        }
        this.record('init');
    }

    /** Bytes from standard input. */
    feed(chunk: Uint8Array): void {
        for (const item of this.reader.feed(chunk)) {
            if (this.ended) {
                return;
            }
            if ('error' in item) {
                this.refuseLine(item.error);
            } else {
                this.line(item.line);
            }
        }
    }

    /** Standard input ended: stop the harness and exit, owing no `done`. */
    end(): void {
        if (this.ended) {
            return;
        }
        for (const item of this.reader.finish()) {
            this.host.log(`nexus-claude-driver: ${item.error}`);
        }
        this.quit(0);
        this.record('end');
    }

    /** One step of models/ClaudeDriver.tla, for the trace check. */
    private record(op: string, args: StepArgs = {}): void {
        if (this.host.step !== undefined) {
            this.host.step(op, args, this.state());
        }
    }

    private state(): DriverState {
        const t = this.open;
        let stage: DriverState['stage'] = 'none';
        if (t !== undefined) {
            stage = t.taken ? 'taken' : t.pushed ? 'pushed' : t.applying ? 'applying' : 'waiting';
        }
        return {
            phase: this.ended ? 'ended' : this.ready ? 'ready' : 'checking',
            resume: this.args.resume === undefined ? 'none' : 'given',
            open: t?.turn ?? 0,
            stage,
            stopping: t?.stopping ?? false,
            textOpen: t?.textOpen ?? false,
            failure: traceFailure(t?.failure),
            interrupting: this.interrupting,
            pending: { ...this.pending },
            carry: { ...(t?.changes ?? {}) },
            inUse: { ...this.inUse },
            last: this.lastTurn,
            secrets: this.secrets,
            asking: this.asking?.ask ?? 0,
            asks: this.asks,
            bus: this.nativeBus,
            own: t?.own ?? 'none',
            woke: this.held !== undefined,
        };
    }

    private quit(code: number): void {
        this.ended = true;
        this.cancelAsk();
        this.cancelMail('The nexus driver ended.');
        const harness = this.harness;
        const close = (): void => {
            this.prompts.close();
            harness?.close();
            this.host.exit(code);
        };
        // A background command outlives Claude's process (recorded): each is stopped first, so that none runs on
        // uncounted after the driver. Its agents end with the process.
        const commands = [...this.children.keys()].filter((id) => this.described.get(id)?.startsWith('c'));
        const stopTask = harness?.stopTask?.bind(harness);
        if (stopTask === undefined || commands.length === 0) {
            close();
            return;
        }
        void Promise.allSettled(commands.map((id) => stopTask(id))).then(close);
    }

    /**
     * The AI's nexus_bus_send (docs/driver-protocol.md, "Native peer messaging"). It names the last turn the server
     * sent, open or not: a turn the harness began itself (to deliver a background agent's result) runs with no Nexus
     * turn open and sends as the session after that turn. Refused from a harness replaced since (`generation`), once
     * the driver has ended, before the credential check, before any turn, while the open turn is being stopped, and on
     * a server that did not echo native-bus. A bus status query (`action`) is taken the same way (the server checks too).
     */
    private async sendMail(generation: number, args: PeerMessage | BusQueryArgs | {ledger: LedgerArgs}, waitMs = 30000) {
        if (this.ended || generation !== this.generation)
            return {receipt: '', error: 'Send from a live nexus session; this one has ended.'};
        const nonce = randomUUID().replaceAll('-', '');
        let msg: ({kind: 'bus-query'; turn: number; nonce: string} & BusQueryArgs) | ({kind: 'bus-send'; turn: number; nonce: string} & PeerMessage) |
            {kind: 'ledger'; turn: number; nonce: string; action: string; id?: string; what?: string; until?: string; how_to_stop?: string; state?: string; note?: string};
        if ('ledger' in args) {
            // nexus_own and nexus_duty: taken by the server as a bus-send is (the last turn it sent, not while stopping).
            if (!this.nativeBus || !this.ready || this.lastTurn === 0 || this.open?.stopping === true)
                return {receipt: '', error: 'Ask from a live nexus session, after its first prompt and not while it is being stopped.'};
            if (!this.ledger) return {receipt: '', error: 'This nexus server keeps no ledger: update it.'};
            const fields = Object.fromEntries(Object.entries(args.ledger).filter(([key, value]) => key !== 'action' && value !== undefined)) as Record<string, string>;
            msg = {kind: 'ledger' as const, turn: this.lastTurn, nonce, action: args.ledger.action, ...fields};
        } else if ('action' in args) {
            // From the live session, as a bus-send is: the last turn the server sent, open or not, so a background
            // child still asks after its AI's turn has ended (rough edge re-3a0bfffc: every board call failed then).
            if (!this.nativeBus || !this.ready || this.lastTurn === 0 || this.open?.stopping === true)
                return {receipt: '', error: 'Ask from a live nexus session on a server with native messaging, after its first prompt and not while it is being stopped.'};
            if (!this.busStatus) return {receipt: '', error: 'Bus status unavailable on this server.'};
            msg = {kind: 'bus-query' as const, turn: this.lastTurn, nonce, ...args};
            return this.request(msg, undefined, waitMs);
        } else {
            if (!this.nativeBus || !this.ready || this.lastTurn === 0 || this.open?.stopping === true) {
                this.record('bus-refused');
                return {receipt: '', error: 'Send from a live nexus session on a server with native messaging, after its first prompt and not while it is being stopped.'};
            }
            // A server from before timers would take every's in or at as one wake and drop the repeat: refused here.
            if (args.every !== undefined && !this.repeatWakes)
                return {receipt: '', error: 'This nexus server does not repeat timed messages (every): update nexus.'};
            msg = {kind: 'bus-send' as const, turn: this.lastTurn, nonce, ...args};
        }
        return this.request(msg, () => { this.record('bus-send', {turn: msg.turn}); });
    }

    /**
     * nexus_health's answer (health.ts; docs/driver-protocol.md): the tools are up (the call came over them), with each
     * time Claude Code marked their server failed and a reconnect brought it back in this process (tool-link.ts), the bus asked once for pending, at most kHealthWaitMs, when the server
     * answers bus queries, else named by the kind of bus this AI has, and the sub-agents running, by the label Claude
     * gave each, with the background programs counted (slots.ts runningReadout).
     */
    private async health(generation: number): Promise<string> {
        let bus: HealthBus;
        if (this.nativeBus && this.busStatus) {
            const {receipt, error} = await this.sendMail(generation, {action: 'pending'}, kHealthWaitMs);
            bus = {kind: 'query', error: Boolean(error), text: error || receipt};
        } else bus = this.nativeBus ? {kind: 'native'} : this.args.busSender ? {kind: 'sender'} : {kind: 'none'};
        // A workflow's running agents are sub-agents, one each (childEntries); a workflow running none, a program.
        const entries = this.childEntries();
        const agents = entries.filter((e) => e.agent).map((e) => e.label);
        return healthText(this.toolDrops, bus,
            runningReadout('claude', agents, entries.length - agents.length, this.args.maxSubagents ?? kDefaultMaxSubagents),
            this.meterSnapshot());
    }

    private recordQuota(minutes: number, usedPercent: number, model?: string): void {
        if (!Number.isSafeInteger(minutes) || minutes < 1 || minutes > 525600) return;
        if (!Number.isFinite(usedPercent) || usedPercent < 0 || usedPercent > 2147483647) return;
        const name = model !== undefined && model !== '' ? model : undefined;
        this.meterQuota.set(`${minutes}:${name ?? ''}`, { minutes, usedPercent, ...(name === undefined ? {} : { model: name }) });
    }

    private applyPrimaryModel(model: unknown): void {
        if (typeof model !== 'string' || model === '') return;
        this.meterPrimaryModel = model;
        const win = this.meterModelWindows.get(model);
        if (win !== undefined) this.meterContextWindow = win;
    }

    private foldTurnMeter(): void {
        if (this.meterProcessTokens !== undefined) {
            this.meterPriorTokens = addTokenCounts(this.meterPriorTokens, this.meterProcessTokens);
            this.meterProcessTokens = undefined;
        }
        for (const counts of this.meterTurnMessages.values()) {
            this.meterPriorTokens = addTokenCounts(this.meterPriorTokens, counts);
        }
        this.meterTurnMessages.clear();
        if (this.meterProcessCost !== undefined) {
            this.meterPriorCost += this.meterProcessCost;
            this.meterProcessCost = undefined;
        }
    }

    private resetConversationMeter(): void {
        this.meterPriorTokens = { input: 0, output: 0, cachedRead: 0, cachedWrite: 0 };
        this.meterProcessTokens = undefined;
        this.meterTurnMessages.clear();
        this.meterPriorCost = 0;
        this.meterProcessCost = undefined;
        this.meterContextUsed = undefined;
        this.meterContextWindow = undefined;
    }

    private meterSnapshot(): MeterSnapshot {
        const hasTokens = this.meterProcessTokens !== undefined
            || this.meterTurnMessages.size > 0
            || this.meterPriorTokens.input > 0
            || this.meterPriorTokens.output > 0
            || this.meterPriorTokens.cachedRead > 0
            || this.meterPriorTokens.cachedWrite > 0;
        let tokens: MeterTokens | undefined;
        if (hasTokens) {
            let sum = addTokenCounts(this.meterPriorTokens, this.meterProcessTokens ?? kZeroTokens);
            for (const counts of this.meterTurnMessages.values()) sum = addTokenCounts(sum, counts);
            tokens = {
                input: sum.input,
                output: sum.output,
                cached_read: sum.cachedRead,
                cached_write: sum.cachedWrite,
            };
        }
        const costUsd = this.meterProcessCost !== undefined || this.meterPriorCost > 0
            ? this.meterPriorCost + (this.meterProcessCost ?? 0)
            : undefined;
        const quota: MeterQuota[] = [...this.meterQuota.values()].map((q) => ({
            minutes: q.minutes,
            used_percent: q.usedPercent,
            ...(q.model === undefined ? {} : { model: q.model }),
        }));
        return {
            ...(this.meterContextUsed === undefined ? {} : { context_used: this.meterContextUsed }),
            ...(this.meterContextWindow === undefined ? {} : { context_window: this.meterContextWindow }),
            ...(tokens === undefined ? {} : { tokens }),
            ...(costUsd === undefined ? {} : { cost_usd: costUsd }),
            ...(quota.length === 0 ? {} : { quota }),
        };
    }

    private recordResultMeter(r: SDKResultMessage): void {
        if (Number.isFinite(r.total_cost_usd) && r.total_cost_usd >= 0) {
            this.meterProcessCost = r.total_cost_usd;
        }
        const modelUsage = (r as { modelUsage?: unknown }).modelUsage;
        if (typeof modelUsage === 'object' && modelUsage !== null) {
            const entries = Object.entries(modelUsage as Record<string, unknown>);
            let sum: TokenCounts = { input: 0, output: 0, cachedRead: 0, cachedWrite: 0 };
            let sawAny = false;
            for (const [model, raw] of entries) {
                if (typeof raw !== 'object' || raw === null) continue;
                const m = raw as Record<string, unknown>;
                const win = wholeCount(m['contextWindow']);
                if (win !== undefined && win > 0 && model !== '') {
                    this.meterModelWindows.set(model, win);
                }
                const inp = wholeCount(m['inputTokens']);
                const out = wholeCount(m['outputTokens']);
                const read = wholeCount(m['cacheReadInputTokens']);
                const write = wholeCount(m['cacheCreationInputTokens']);
                if (inp !== undefined || out !== undefined || read !== undefined || write !== undefined) {
                    sawAny = true;
                    sum = addTokenCounts(sum, {
                        input: inp ?? 0,
                        output: out ?? 0,
                        cachedRead: read ?? 0,
                        cachedWrite: write ?? 0,
                    });
                }
            }
            if (this.meterPrimaryModel !== undefined && this.meterModelWindows.has(this.meterPrimaryModel)) {
                this.meterContextWindow = this.meterModelWindows.get(this.meterPrimaryModel);
            } else if (entries.length === 1 && entries[0] !== undefined) {
                const onlyWin = this.meterModelWindows.get(entries[0][0]);
                if (onlyWin !== undefined) this.meterContextWindow = onlyWin;
            }
            if (sawAny) {
                this.meterTurnMessages.clear();
                this.meterProcessTokens = sum;
                return;
            }
        }
        // Fallback for synthetic harnesses or results that only populate result.usage.
        const u = r.usage as unknown as Record<string, unknown>;
        const inp = wholeCount(u['input_tokens']);
        const out = wholeCount(u['output_tokens']);
        const read = wholeCount(u['cache_read_input_tokens']);
        const write = wholeCount(u['cache_creation_input_tokens']);
        if (inp !== undefined || out !== undefined || read !== undefined || write !== undefined) {
            this.meterTurnMessages.clear();
            this.meterProcessTokens = addTokenCounts(this.meterProcessTokens ?? kZeroTokens, {
                input: inp ?? 0,
                output: out ?? 0,
                cachedRead: read ?? 0,
                cachedWrite: write ?? 0,
            });
        }
    }

    /** Writes `msg` and waits for the server's bus-result with its nonce, at most waitMs (30 seconds unless given). */
    private request(msg: Extract<DriverMessage, {nonce: string}>, written?: () => void, waitMs = 30000) {
        if (Buffer.byteLength(encode(msg)) > 1024 * 1024)
            return Promise.resolve({receipt: '', error: 'This message exceeds the nexus driver line limit.'});
        const nonce = msg.nonce;
        return new Promise<{receipt: string; error: string}>(resolve => {
            const timer = setTimeout(() => {
                finish({receipt: '', error: 'nexus did not confirm delivery in time.'});
            }, waitMs);
            const finish = (result: {receipt: string; error: string}) => {
                clearTimeout(timer);
                this.mail.delete(nonce);
                resolve(result);
            };
            this.mail.set(nonce, finish);
            this.write(msg);
            written?.();
        });
    }

    /**
     * nexus_rough_edge and nexus_asked (docs/house.md): one `house` line naming the last turn the server sent, as a
     * bus-send does (a turn the harness began itself sends as the session after it), answered by its bus-result. It
     * changes nothing of the turn's state machine (models/ClaudeDriver.tla), so, like a bus-query, it records no step.
     * Refused here from a replaced harness, after the end, on a server that did not name "house", before the
     * credential check or any turn, and while the open turn is being stopped.
     */
    private async houseSend(generation: number, fields: HouseFields) {
        if (this.ended || generation !== this.generation)
            return {receipt: '', error: 'Use this from a live nexus session; this one has ended.'};
        const offered = fields.action === 'discord' ? this.house.discord === true
            : fields.action === 'version' ? this.house.versionTool === true
            : fields.action === 'ui' ? this.house.ui === true : this.house.house;
        if (!offered)
            return {receipt: '', error: fields.action === 'discord' ? 'This nexus server does not offer nexus_discord.' :
                fields.action === 'version' ? 'This nexus server does not offer nexus_version.' :
                fields.action === 'ui' ? 'This nexus server does not offer nexus_ui (it has no window).' :
                'This nexus server does not keep rough edges or rounds.'};
        if (!this.ready || this.lastTurn === 0 || this.open?.stopping === true)
            return {receipt: '', error: 'Use this from a live nexus session, after its first prompt and not while it is being stopped.'};
        return this.request({kind: 'house', turn: this.lastTurn, nonce: randomUUID().replaceAll('-', ''), ...fields},
            undefined, fields.action === 'discord' ? 35000 : 30000);
    }

    private async moxMailSend(generation: number, fields: MailFields) {
        if (this.ended || generation !== this.generation)
            return {receipt: '', error: 'Use this from a live nexus session; this one has ended.'};
        if (!this.mailFeature)
            return {receipt: '', error: 'This nexus server does not offer nexus_mail.'};
        if (!this.ready || this.lastTurn === 0 || this.open?.stopping === true)
            return {receipt: '', error: 'Use this from a live nexus session, after its first prompt and not while it is being stopped.'};
        return this.request({kind: 'mail', turn: this.lastTurn, nonce: randomUUID().replaceAll('-', ''), ...fields}, undefined, 35000);
    }

    private async bskySend(generation: number, fields: BskyFields) {
        if (this.ended || generation !== this.generation)
            return {receipt: '', error: 'Use this from a live nexus session; this one has ended.'};
        if (!this.bskyOffered)
            return {receipt: '', error: 'This nexus server does not offer nexus_bsky.'};
        if (!this.ready || this.lastTurn === 0 || this.open?.stopping === true)
            return {receipt: '', error: 'Use this from a live nexus session, after its first prompt and not while it is being stopped.'};
        return this.request({kind: 'bsky', turn: this.lastTurn, nonce: randomUUID().replaceAll('-', ''), ...fields}, undefined, 35000);
    }

    /** Sends still waiting for their bus-result are answered `why`: the driver ended, or the harness was replaced. A
     * turn's end leaves them waiting, as the server answers every bus-send it reads. */
    private cancelMail(why: string): void {
        for (const finish of [...this.mail.values()]) finish({receipt: '', error: why});
    }

    private cancelAsk(): void {
        const open = this.asking;
        if (open !== undefined) {
            this.asking = undefined;
            open.resolve('refused: cancelled');
        }
    }

    private write(m: DriverMessage): void {
        if (!this.ended) {
            if (m.kind === 'done') {
                // The driver names "settled": it says the turn's queue is final before every done, steered or not.
                this.host.write(encode({ kind: 'settled', turn: m.turn, aborted: m.outcome === 'stopped' }));
            }
            this.host.write(encode(m));
        }
    }

    /**
     * Writes busy when it changes: with no Nexus turn open, Claude runs a turn of its own or has results queued that it
     * will begin one for (docs/driver-protocol.md, busy; models/ClaudeChildAgents.tla, Busy). Its counted tasks are
     * child-agents.
     */
    private syncBusy(): void {
        const busy = this.open === undefined && (this.queued || this.claudeTurn);
        if (busy !== this.busy && !this.ended) {
            this.busy = busy;
            this.write({ kind: 'busy', busy });
        }
    }

    private error(cause: string, fix: string, code: ErrorCode, turn?: number, resetsAt?: number): void {
        const m: DriverMessage = { kind: 'error', cause: cut(whole(cause), 4000), fix, code,
            ...(resetsAt === undefined ? {} : { resets_at: resetsAt }) };
        this.write(turn === undefined ? m : { ...m, turn });
    }

    /** Runs `op` after every operation before it. */
    private enqueue(op: () => Promise<void>): void {
        this.chain = this.chain.then(op).catch((e: unknown) => {
            this.fail(`the driver failed: ${message(e)}`);
        });
    }

    // ---- The harness ----

    // Keep the durable refresh grant outside the SDK. A changed access token requires a new SDK process,
    // since the running one already consumed its credential descriptor.
    private async refreshCredential(): Promise<boolean> {
        const result = await this.host.refreshCredential?.().catch(() => 'unavailable' as const);
        if (this.ended) return false;
        if (result === 'changed' || result === 'same') return result === 'changed';
        if (result === 'sign-in') {
            this.refuseCredential('The selected Claude login is missing or its verified email does not match.', tokenFix(this.args));
        } else {
            this.error('The verified Claude login could not be checked or refreshed.', 'Check the credential helper and provider connection, then retry.', 'harness', this.open?.turn);
            if (this.open) this.write({ kind: 'done', turn: this.open.turn, outcome: 'error' });
            this.quit(1);
        }
        return false;
    }

    /** The count of child-agents, with what each works on: its task's own description as Claude reported it at
     * task_started (cut to one line of 120 characters; "" for none, or a shell backgrounded with none), only when one
     * has a label (docs/driver-protocol.md, child-agents labels). */
    private writtenModels = '';                 // the models the last child-agents named, joined (writeChildren)
    private writtenLabels = '';                 // and its labels
    private writtenCount = 0;                   // and its count

    /** What the child-agents line counts, one entry each: every counted task, except a workflow running agents, which
     * is its running agents (workflows), labelled by the workflow's name and the agent's own label. */
    private childEntries(): {label: string; model: string; effort: string; agent: boolean}[] {
        const entries: {label: string; model: string; effort: string; agent: boolean}[] = [];
        for (const id of this.children.keys()) {
            const workflow = this.workflows.get(id);
            if (workflow !== undefined && workflow.agents.length > 0) {
                for (const a of workflow.agents) entries.push({label: `${workflow.name}: ${oneLine(a.label)}`, model: a.model, effort: '', agent: true});
                continue;
            }
            const tool = this.taskTools.get(id) ?? '';
            entries.push({label: this.labels.get(id) ?? '', model: this.toolModels.get(tool) ?? '',
                effort: this.toolEfforts.get(tool) ?? '', agent: !(this.described.get(id)?.startsWith('c') ?? false)});
        }
        return entries;
    }

    private writeChildren(): void {
        // At most 1024 labels (the server lets go of more); the count stays the real number.
        const all = this.childEntries();
        const shown = all.slice(0, 1024);
        const labels = shown.map((e) => cut(e.label, 120));
        const models = shown.map((e) => cut(e.model, 120));
        const efforts = shown.map((e) => cut(e.effort, 16));
        this.writtenModels = models.join('\n');
        this.writtenLabels = labels.join('\n');
        this.writtenCount = all.length;
        this.write({kind: 'child-agents', count: all.length,
            ...(labels.some((label) => label !== '') ? {labels} : {}),
            ...(models.some((model) => model !== '') ? {models} : {}),
            ...(efforts.some((effort) => effort !== '') ? {efforts} : {})});
    }

    /**
     * Claude Code's compaction of the AI's context, as the server's one bubble (docs/compaction.md): its status
     * "compacting" begins it (Claude Code says it again every 30 s while it runs: one start), and its next status
     * that is no longer "compacting" or "requesting" (null, with compact_result "success" or "failed") ends it.
     * An end with no compact_result counts as compacted only when its compact_boundary came while it ran; otherwise it
     * is written as failed, which the server logs and never shows. A compact_boundary outside a compaction says nothing
     * new. Measured from the SDK's types (SDKStatusMessage, SDKCompactBoundaryMessage) and Claude Code 2.1.322's own
     * emitting code; no recording of a live compaction exists yet.
     */
    private compaction(m: SDKMessage): void {
        if (m.type !== 'system') return;
        if (m.subtype === 'compact_boundary') {
            if (this.compacting) this.compactBoundary = true;
            return;
        }
        if (m.subtype !== 'status') return;
        if (m.status === 'compacting') {
            if (!this.compacting) {
                this.compacting = true;
                this.compactBoundary = false;
                this.write({ kind: 'compaction', phase: 'start' });
            }
            return;
        }
        if (m.status === 'requesting' || !this.compacting) return;
        const ok = m.compact_result === 'success' || (m.compact_result === undefined && this.compactBoundary);
        this.compacting = false;
        this.compactBoundary = false;
        this.write({ kind: 'compaction', phase: 'end', ok });
    }

    private launch(resume: string | undefined): void {
        // A compaction the old process left open ended with it: the server clears its bubble when the turn or the
        // driver ends, and the new process begins with none.
        this.compacting = false;
        this.compactBoundary = false;
        if (this.children.size) {
            this.children.clear();
            this.writtenCount = 0;
            this.write({kind: 'child-agents', count: 0});
        }
        // The old process ended with its agents, and with any turn it began (a background command it ran was stopped
        // first: replace).
        this.background.clear();
        this.nested.clear();
        this.foreground.clear();
        this.described.clear();
        this.labels.clear();
        this.workflows.clear();
        this.taskTools.clear();
        this.toolModels.clear();
        this.toolEfforts.clear();
        this.writtenModels = '';
        this.finished = [];
        this.commands = 0;
        this.held = undefined;
        this.queued = false;
        this.claudeTurn = false;
        this.quelled = false;
        this.syncBusy();
        this.cancelMail('The Claude harness was started again; nothing waits for this send.');
        const generation = ++this.generation;
        this.ready = false;
        this.prompts = new Prompts((m) => { this.took(m); });
        this.replaced = new Promise<void>((resolve) => { this.replace = resolve; });
        const start: HarnessStart = { prompts: this.prompts, cwd: this.args.cwd, settingSources: this.args.settingSources,
            limited: this.args.limit === 'cwd', ...(this.args.writeDirs ? {writeDirs: this.args.writeDirs} : {}), keepsOut: [...(this.args.keepsOut ?? [])],
            askSecret: (account, what, why) => this.askSecret(generation, account, what, why),
            askVaultSecret: (name) => this.askVaultSecret(generation, name) };
        start.queryBus = query => this.sendMail(generation, query);
        start.health = () => this.health(generation);
        start.ledger = ledger => this.sendMail(generation, {ledger});
        start.sendMail = args => this.sendMail(generation, args);
        start.reserve = () => this.reserve;
        start.cairn = () => this.cairn;
        start.vault = () => this.vault;
        start.fleetConfig = () => this.fleetConfig;
        start.sprint = () => this.sprint;
        start.toolkit = () => this.toolkit;
        start.nova = () => this.nova;
        start.roadmap = () => this.roadmap;
        start.supportsNativeMail = () => this.nativeBus;
        start.house = {server: () => this.house, watch: (changed) => { this.houseChanged = changed; },
            call: (fields) => this.houseSend(generation, fields)};
        start.bsky = {offered: () => this.bskyOffered, watch: (changed) => { this.bskyChanged = changed; },
            call: (fields) => this.bskySend(generation, fields)};
        start.mail = {server: () => this.mailFeature, watch: (changed) => { this.mailChanged = changed; },
            call: (fields) => this.moxMailSend(generation, fields)};
        if (this.args.noSandbox) start.noSandbox = true;
        // GitHub and ssh on the person's logins for every walled AI, as the RPC drivers give theirs (broker.ts); the
        // admin, unwalled, has gh and ssh themselves. Logged as the AI's bus name, else the server's tool principal.
        else start.broker = () => ({ai: busName(this.args.busSender) ?? this.toolPrincipal ?? '', home: this.args.cwd,
            ...(this.args.sshLogins?.length ? {logins: this.args.sshLogins} : {}),
            ...(this.vault ? {registry: [this.vault.helper, this.vault.store, ...(this.vault.project ? [this.vault.project] : [])]} : {})});
        this.sweepLedger = start.ledger;
        this.sweepBroker = start.broker;
        if (this.args.busSender) start.busSender = this.args.busSender;
        if (this.args.busListener) start.busListener = this.args.busListener;
        if (this.args.gitRemote) start.gitRemote = this.args.gitRemote;
        if (this.args.gitHosts) start.gitHosts = this.args.gitHosts;
        if (this.args.readDirs) start.readDirs = this.args.readDirs;
        if (this.args.memoryDir) start.memoryDir = this.args.memoryDir;
        if (this.args.noMemory) start.noMemory = true;
        start.maxSubagents = this.args.maxSubagents ?? kDefaultMaxSubagents;
        if (resume === undefined) {
            start.sessionId = this.host.newSessionId();
        } else {
            start.resume = resume;
        }
        // A harness started again (a --resume id Claude does not know) runs with the settings in use, not the start's.
        const model = this.inUse.model ?? this.args.model;
        if (model !== undefined && model !== '') {
            start.model = model;
        }
        const effort = this.inUse.effort ?? this.args.effort;
        if (effort !== undefined) {
            start.effort = effort;
        }
        if (this.args.claudePath !== undefined) {
            start.claudePath = this.args.claudePath;
        }
        let harness: Harness;
        try {
            const setupGuide = this.args.primarySession ? '' : readFileSync(new URL('ai-setup.txt', import.meta.url), 'utf8').trim();
            // The file-access rule (owner, 2026-11-30: "find / is explicitly forbidden"), for every session, the
            // primary one too; the hook refuses such a command as well (roots.ts).
            const fileRule = readFileSync(new URL('file-access-rule.txt', import.meta.url), 'utf8').trim();
            // Children on any model at any effort, medium unless the AI chooses (owner, 2026-12-18): every session's.
            const childChoice = childChoiceLine(readFileSync(new URL('child-choice.txt', import.meta.url), 'utf8'));
            start.startupContext = [this.args.startupContext, setupGuide, fileRule, childChoice].filter(Boolean).join('\n\n');
            harness = this.host.startHarness(start);
        } catch (e) {
            this.fail(`the Claude harness did not start: ${message(e)}`);
            return;
        }
        this.harness = harness;
        this.starting = this.check(harness, generation, start.sessionId ?? start.resume ?? '');
        void this.pump(harness, generation);
    }

    /** The credential check, before any prompt: a first-party subscription login and no API key, or a refusal. */
    private async check(harness: Harness, generation: number, sessionId: string): Promise<void> {
        const current = () => generation === this.generation && !this.ended;
        let info: AccountInfo;
        try {
            info = await harness.accountInfo();
        } catch (e) {
            if (!current()) {
                return;
            }
            const why = message(e);
            if (this.args.resume !== undefined && sessionId === this.args.resume && isSessionNotFound(why)) {
                this.notFound(harness);
                this.record('lost');
                return;
            }
            this.fail(`the Claude harness did not start: ${why}`);
            return;
        }
        if (!current()) {
            return;
        }
        const provider = info.apiProvider ?? 'firstParty';
        const keySource = info.apiKeySource ?? 'none';
        const plan = info.subscriptionType ?? '';
        const token = info.tokenSource ?? '';
        let billing: Billing;
        // An auth token (ANTHROPIC_AUTH_TOKEN) bills the API; the account's OAuth token (CLAUDE_CODE_OAUTH_TOKEN) does not.
        const apiToken = /api.?key|helper/i.test(token) || (/auth.?token/i.test(token) && !/oauth/i.test(token));
        if (provider !== 'firstParty' || keySource !== 'none' || apiToken) {
            billing = 'api-key';
        } else if (plan !== '') {
            billing = 'subscription';
        } else if (/oauth/i.test(token)) {
            // The account's token from `claude setup-token` (account.ts) is a subscription's, and Claude may not name
            // the plan for it; but Claude must say it is using that token, or the session is refused.
            billing = 'subscription';
        } else {
            billing = 'none';
        }
        if (this.args.verified && billing === 'subscription' && token !== 'CLAUDE_CODE_OAUTH_TOKEN_FILE_DESCRIPTOR') {
            this.refuseCredential('Claude did not use the verified account credential supplied on its descriptor.', tokenFix(this.args));
            return;
        }
        this.plan = plan;
        this.write(plan === '' ? { kind: 'credential', billing } : { kind: 'credential', billing, plan: whole(plan) });
        if (billing === 'api-key') {
            this.refuseCredential(`Claude would bill ${provider === 'firstParty' ? `an API key or auth token (apiKeySource ${keySource}${token === '' ? '' : `, tokenSource ${token}`})` : `the ${provider} provider`}, not a subscription login; nexus runs Claude only on a subscription`,
                `remove the API key or provider setting Claude finds (an apiKeyHelper in the account's settings, or a provider in managed settings), then ${tokenFix(this.args)}`);
            this.record('refused');
            return;
        }
        if (billing === 'none') {
            this.refuseCredential('Claude has no subscription login: the account reports no subscription',
                tokenFix(this.args));
            this.record('refused');
            return;
        }
        if (harness.refreshCatalog) {
            await harness.refreshCatalog();
            if (!current()) return;
        }
        void harness.usage_EXPERIMENTAL_MAY_CHANGE_DO_NOT_RELY_ON_THIS_API_YET?.({skipBehaviors: true}).then(usage => {
            if (!current()) return;
            for (const [minutes, percent] of [[300, usage.rate_limits?.five_hour?.utilization],
                [10080, usage.rate_limits?.seven_day?.utilization]] as const) {
                if (typeof percent === 'number' && percent >= 0 && percent <= 100) {
                    this.write({kind: 'quota', minutes, used_percent: Math.round(percent)});
                    this.recordQuota(minutes, percent);
                }
            }
            for (const bucket of usage.rate_limits?.model_scoped ?? []) {
                const percent = bucket.utilization;
                if (bucket.display_name.trim().toLowerCase().startsWith('fable') &&
                    typeof percent === 'number' && percent >= 0 && percent <= 100) {
                    this.write({kind: 'quota', minutes: 10080, model: 'Fable', used_percent: Math.round(percent)});
                    this.recordQuota(10080, percent, 'Fable');
                }
            }
        }).catch(() => process.stderr.write('Claude subscription usage is unavailable.\n'));
        this.ready = true;
        this.reportSession(sessionId);
        this.record('checked');
    }

    /**
     * The --resume id is not a session Claude knows, found at the start or once the first turn began: go on in a new
     * session (sequence rule 10). A prompt the old query took never ran; it goes into the new one, after the new
     * session's credential check, with the settings in use. A turn being stopped ends: nothing runs any more. An
     * interrupt the old query had not answered goes with it.
     */
    private notFound(old: Harness): void {
        old.close();
        this.cancelAsk();
        const id = this.args.resume ?? '';
        const t = this.open;
        if (t !== undefined) {
            this.closeText(t);
        }
        this.error(`Claude does not know the session ${id} in ${this.args.cwd}; the conversation goes on in a new session, without the earlier history`,
            'nothing to do: the new session is reported next', 'session-not-found', t?.turn);
        delete this.args.resume;
        this.resetConversationMeter();
        this.interrupting = 0;
        this.replace();
        this.launch(undefined);
        if (t === undefined) {
            return;
        }
        delete t.failure;
        if (t.stopping) {
            this.finish(t, 'stopped');
            return;
        }
        if (t.own === 'wake') {
            // The harness whose turn it was is gone, with its agents; the wake has no prompt for the new one.
            this.finish(t, 'error');
            return;
        }
        delete t.own;           // the new session has no turn of its own: this turn's prompt goes in as any other's
        for (const st of t.steers) {
            // Pushed into the old query and not taken in: it goes again, after the prompt, into the new one.
            if (!st.taken) {
                st.pushed = false;
                delete st.message;
            }
        }
        const begun = t.pushed;
        t.applying = false;
        t.pushed = false;
        t.taken = false;
        delete t.message;
        t.streamed = new Set();
        if (begun) {
            this.enqueue(() => this.begin(t));
        }
    }

    /** Whether `why` is Claude not knowing the --resume id, and if so, goes on in a new session. */
    private resumeLost(why: string): boolean {
        if (this.args.resume === undefined || !isSessionNotFound(why) || this.harness === undefined) {
            return false;
        }
        this.notFound(this.harness);
        return true;
    }

    /** The account began drawing on paid extra usage: the turn goes on, nothing is written to the server (the person
     *  sees nothing of it: Glenn, 2026-12-12, "I don't even want to see this in nexus OK?"), and the driver's own log
     *  says it once per process. */
    private extraUsage(): void {
        if (this.extraUsageSaid || this.ended) {
            return;
        }
        this.extraUsageSaid = true;
        this.host.log(`nexus-claude-driver: ${this.args.account} is now using paid extra usage; the turn goes on`);
    }

    private refuseCredential(cause: string, fix: string): void {
        this.cancelAsk();
        const turn = this.open?.turn;
        if (this.open !== undefined) {
            this.closeText(this.open);
        }
        this.error(cause, fix, 'no-credential', turn);
        if (turn !== undefined) {
            this.write({ kind: 'done', turn, outcome: 'error' });
            this.open = undefined;
        }
        this.quit(1);
    }

    /** The harness failed in a way the driver cannot go on from: the open turn is left for the server to cut. */
    private fail(cause: string): void {
        if (this.ended) {
            return;
        }
        this.error(cause, 'send the prompt again: nexus-server starts the driver again and resumes the session', 'harness', this.open?.turn);
        this.quit(1);
        this.record('failed');
    }

    private reportSession(id: string): void {
        if (id === '' || id === this.session || !isSessionId(id)) {
            return;
        }
        this.session = id;
        this.write({ kind: 'session', id });
        this.host.title?.learn(id);
        this.reportTitle();
    }

    /** Claude Code's name for the session, when it changed (session-title.ts; models/HarnessName.tla Check): read
     * when the session is known and after each turn's done, by when Claude has written the title it gives a session
     * from its first prompt, and any /rename the turn made. */
    private reportTitle(): void {
        if (this.ended) {
            return;
        }
        const name = this.host.title?.check();
        if (name !== undefined) {
            this.write({ kind: 'name', text: name });
        }
    }

    private async pump(harness: Harness, generation: number): Promise<void> {
        let why = 'the Claude harness ended its stream';
        try {
            for await (const m of harness) {
                if (generation !== this.generation || this.ended) {
                    return;
                }
                this.take(m);
            }
        } catch (e) {
            why = `the Claude harness failed: ${message(e)}`;
        }
        // A failure during the credential check is that check's to report (a --resume id Claude does not know ends
        // the stream and fails accountInfo() alike); after it, the harness is gone.
        await this.starting;
        if (generation !== this.generation || this.ended) {
            return;
        }
        if (this.resumeLost(why)) {
            this.record('lost');
        } else {
            this.fail(why);
        }
    }

    /** The query read a prompt: the open turn's, unless that was withdrawn or belongs to a harness replaced since. */
    private took(m: SDKUserMessage): void {
        const t = this.open;
        if (t?.message !== m || this.ended) {
            return;
        }
        t.taken = true;
        delete t.message;
        this.record('take');
    }

    // ---- From the server ----

    private line(bytes: Uint8Array): void {
        const d = decodeServerLine(bytes);
        if ('error' in d) {
            this.refuseLine(d.error, d.turn);
            return;
        }
        const m = d.message;
        switch (m.kind) {
            case 'send':
                if (this.open !== undefined) {
                    this.refuse(`send of turn ${m.turn} arrived while turn ${this.open.turn} is open`, m.turn);
                } else if (m.turn <= this.lastTurn) {
                    this.refuse(`send of turn ${m.turn} does not follow turn ${this.lastTurn}`, m.turn);
                } else {
                    this.send(m.turn, m.prompt, m.wake === true);
                }
                break;
            case 'stop':
                this.stop(m.turn);
                this.record('stop', { turn: m.turn });
                break;
            case 'steer':
                this.steer(m.turn, m.id, m.text);
                break;
            case 'settings':
                this.settings(m);
                break;
            case 'server':
                if (this.sawServer) {
                    this.refuse('a second server message arrived; the server writes its features once, before any send');
                } else if (this.lastTurn > 0) {
                    this.refuse(`a server message arrived after turn ${this.lastTurn}'s send; it comes before any send`);
                } else {
                    this.sawServer = true;
                    this.reserve = m.reserve && m.reserveContext ? {helper: m.reserve, store: m.reserveContext, ...(m.toolPrincipal ? {principal: m.toolPrincipal, project:this.args.cwd} : {})} : undefined;
                    this.cairn = m.cairn && m.cairnStore ? {helper: m.cairn, store: m.cairnStore,
                        ...(m.cairnSession ? {args: [m.cairnSession, ...(m.cairnPrevious ? [m.cairnPrevious] : [])]} : {})} : undefined;
                    this.fleetConfig = m.fleetConfig && m.fleetStore && m.toolPrincipal ? {helper: m.fleetConfig, store: m.fleetStore, principal: m.toolPrincipal, project: this.args.cwd, ...(m.fleetScope ? {scope:m.fleetScope} : {})} : undefined;
                    this.vault = m.vault && m.vaultContext ? {helper: m.vault, store: m.vaultContext, project: this.args.cwd} : undefined;
                    this.sprint = m.sprint && m.sprintServices && m.toolPrincipal ? {helper: m.sprint, principal: m.toolPrincipal, services: m.sprintServices, project: this.args.cwd, ...(this.args.noSandbox ? {admin: true} : {})} : undefined;
                    this.toolkit = m.toolkit;
                    this.toolPrincipal = m.toolPrincipal;
                    const fleet = [...(this.args.noSandbox ? ['--admin'] : []), ...(m.fleetStore && m.toolPrincipal ? [m.fleetStore, m.toolPrincipal] : [])];
                    this.nova = m.nova ? {helper: m.nova, ...(m.sandbox ? {sandbox: m.sandbox, workDir: this.args.cwd} : {}), ...(fleet.length ? {fleet} : {})} : undefined;
                    this.roadmap = m.roadmap;
                    this.nativeBus = m.features.includes('native-bus');
                    this.busStatus = m.features.includes('bus-status');
                    this.ledger = m.features.includes('ledger');
                    this.repeatWakes = m.features.includes('repeat-wakes');
                    this.secrets = m.features.includes('secrets');
                    this.house = {house: m.features.includes('house'), ui: m.features.includes('ui'),
                        versionTool: m.features.includes('version'),
                        discord: m.features.includes('discord'),
                        ...(m.source !== undefined ? {source: m.source} : {}),
                        ...(m.build !== undefined ? {build: m.build} : {}), ...(m.version !== undefined ? {version: m.version} : {})};
                    this.houseChanged?.();
                    this.bskyOffered = m.features.includes('bsky');
                    this.bskyChanged?.();
                    this.mailFeature = m.features.includes('mail');
                    this.mailChanged?.();
                    if (this.secrets || this.nativeBus) {
                        this.record('server');
                    }
                }
                break;
            case 'bus-result':
                this.mail.get(m.nonce)?.(m);
                break;
            case 'secret':
                this.secret(m);
                break;
            case 'unknown':
                break;
        }
    }

    private refuseLine(why: string, turn?: number): void {
        this.refuse(`the server sent a line the driver refused: ${why}`, turn);
    }

    /** A line from the server the driver cannot accept: one protocol error, then the end (sequence rule 4). */
    private refuse(cause: string, turn?: number): void {
        this.error(cause, 'the server must keep docs/driver-protocol.md: one message per line, turns in order, each after the last one\'s done', 'protocol', turn);
        this.quit(3);
    }

    /** The settings received so far go with this turn: a stop before it starts gives them back (finish). */
    private send(turn: number, prompt: string, wake: boolean): void {
        this.lastTurn = turn;
        if (isGoalCommand(prompt)) this.goalAsked = true;
        const t: Turn = {
            turn, prompt, changes: this.pending, applying: false, pushed: false, taken: false, stopping: false,
            textOpen: false, held: '', streamed: new Set(), steers: [],
        };
        this.open = t;
        this.pending = {};
        this.finished = [];
        this.commands = 0;
        const held = this.held;
        if (held === undefined) {
            // Nothing held (none woke, or the harness started again since): a wake's prompt is the turn's prompt.
            this.syncBusy();
            this.record('send', { turn });
            // The sweep writes its own bus-send, so record the turn before it asks the ledger.
            this.jobSweeper.kick();
            this.enqueue(() => this.begin(t));
            return;
        }
        // The turn Claude began itself is this turn's (docs/driver-protocol.md, "Waking the AI"): all of it for the
        // wake's send; first, then the prompt, for a send that crossed the wake. What it held so far goes now.
        this.held = undefined;
        const own = wake ? 'wake' : 'first';
        t.own = own;
        if (wake) {
            // No prompt goes in, so no settings apply: they wait, as they were, for the next send.
            this.pending = t.changes;
            t.changes = {};
        }
        t.pushed = true;
        t.taken = true;
        this.record('send', { turn, kind: own });
        this.jobSweeper.kick();
        this.syncBusy();
        for (const m of held) {
            if (this.ended) return;
            this.take(m, true);
        }
    }

    /**
     * The start of a turn Claude began itself, with no Nexus turn open: it does so only to give the AI what its
     * background agents returned. One wake for it, and the turn is held for the send the wake opens, or one that
     * crossed it; until then Claude's other messages (its agents' counts among them) go on as they come.
     */
    private wake(m: SDKMessage, replay: boolean, requested: boolean): void {
        const prompt = wakePrompt(this.finished, this.commands);
        this.finished = [];
        this.commands = 0;
        this.held = [m];
        if (!replay) {
            // Claude began a turn of its own and runs until its result; with no request seen first (a harness that
            // says none), the turn is what took the results queued.
            if (!requested) this.queued = false;
            this.claudeTurn = m.type !== 'result';
            this.syncBusy();
        }
        this.write({ kind: 'wake', prompt });
        this.record('wake');
    }

    /**
     * A turn's start, after every operation before it (an unanswered interrupt among them): its settings, then its
     * prompt. A stop or the end can come during each await; a --resume id Claude does not know, during the settings,
     * replaces the harness, and the start begins again on the new one once its credential check passes.
     */
    private async begin(t: Turn): Promise<void> {
        const waiting = (): boolean => this.open === t && !t.stopping && !t.pushed && !this.ended;
        if (this.args.verified) {
            await this.started();
            if (!waiting() || !this.ready) return;
            const changed = await this.refreshCredential();
            if (!waiting()) return;
            if (changed && !await this.newProcess(t, 'the login was renewed', waiting)) return;
        }
        // The AI's nexus tools, by Claude Code's own status of their server: one marked failed is reconnected, else
        // brought back in a new process, before this turn's prompt, and the AI is told with it (tool-link.ts).
        let status = this.harness;
        if (status?.mcpServerStatus !== undefined) {
            await this.started();
            if (!waiting() || !this.ready) return;
            // A --resume id Claude does not know replaced the harness during the check: the turn starts on the new one.
            status = this.harness;
        }
        if (status?.mcpServerStatus !== undefined) {
            const back = await toolsBack({mcpServerStatus: status.mcpServerStatus.bind(status),
                ...(status.reconnectMcpServer === undefined ? {} : {reconnectMcpServer: status.reconnectMcpServer.bind(status)})},
            (line) => { this.host.log(line); });
            if (!waiting()) return;
            if (back !== undefined) {
                this.toolNote = toolLinkNote(back.outcome, back.cause);
                if (back.outcome === 'reconnected') this.toolDrops.push([back.cause, 'reconnected']);
                if (back.outcome === 'new-host' && !await this.newProcess(t, 'the nexus tools were down', waiting)) return;
            }
        }
        // The images the person pasted go with the prompt as images, each scaled down to fit when it is large; one
        // Claude cannot be given is said in the text to the AI, and to the person as a notice (images.ts).
        let images: PromptImages = { blocks: [], attached: [], refused: [], scaled: [] };
        if (namesIncoming(t.prompt)) {
            images = await promptImages(t.prompt, this.args.cwd, this.host.files, this.host.scaler);
            if (!waiting()) return;
        }
        for (;;) {
            await this.started();
            if (!waiting() || !this.ready) {
                return;
            }
            const generation = this.generation;
            const changes = t.changes;
            const before = { ...this.inUse };
            t.changes = {};
            t.applying = true;
            if (changes.model !== undefined) {
                this.inUse.model = changes.model;
            }
            if (changes.effort !== undefined) {
                this.inUse.effort = changes.effort;
            }
            this.record('apply');
            await this.apply(changes, before, t);
            if (!waiting()) {
                return;
            }
            if (this.replacedSince(t, generation)) {
                continue;
            }
            t.applying = false;
            for (const why of images.refused)
                this.error(`a pasted image was not given to Claude as an image: ${why}`, 'the AI was told its path and why', 'other');
            // The line that says the AI's tools dropped and are back goes with the first prompt after (tool-link.ts).
            const said = promptText(t.prompt, images);
            const notes = [this.stoppedNote, this.toolNote].filter((n): n is string => n !== undefined);
            t.message = this.prompts.push([...notes, said].join('\n\n'), images.blocks);
            this.toolNote = undefined;
            this.stoppedNote = undefined;
            t.pushed = true;
            this.record('push');
            this.pushSteers(t);
            return;
        }
    }

    /**
     * A new Claude process takes over at turn `t`'s start, on the same conversation (`why`: said in the server's log).
     * A background command outlives Claude's process (recorded): each is stopped first, so that none runs on unseen
     * once the new harness counts nothing. Answers whether the start goes on (a stop or the end can come meanwhile).
     */
    private async newProcess(t: Turn, why: string, waiting: () => boolean): Promise<boolean> {
        const old = this.harness;
        const commands = [...this.children.keys()].filter((id) => this.described.get(id)?.startsWith('c'));
        const agents = this.children.size - commands.length;
        const stopTask = old?.stopTask?.bind(old);
        // Claude Code says nothing of a new process to the AI, and its background work ends with the old one: the AI is
        // told what stopped and why, with the next prompt, and never that it was a restart (there was none). Nothing
        // is said when nothing ran.
        this.stoppedNote = this.children.size === 0 ? undefined : stoppedNote(why, commands.length, agents);
        // Said in the server's log: a new Claude process is a restart the AI notices, and was unexplained there
        // (2026-12-02, 13:30Z: the login renewed, the next turn's start replaced the harness).
        this.host.log(`nexus-claude-driver: ${why}: a new Claude process takes over at turn ${String(t.turn)}`
            + (commands.length > 0 ? `, after stopping ${String(commands.length)} background command${commands.length === 1 ? '' : 's'}` : ''));
        if (stopTask !== undefined && commands.length > 0) {
            await Promise.allSettled(commands.map((id) => stopTask(id)));
            if (!waiting()) return false;
        }
        this.prompts.close();
        this.harness?.close();
        this.replace();
        this.toolDrops = [];
        this.foldTurnMeter();
        this.args.resume = this.session;
        this.launch(this.session);
        this.record('relaunch');
        return true;
    }

    /** The model in use goes back to `model` (absent: the start's). */
    private modelBack(model: string | undefined): void {
        if (model === undefined) {
            delete this.inUse.model;
        } else {
            this.inUse.model = model;
        }
    }

    /** Whether the harness was replaced (a --resume id lost) while turn `t`'s settings went to it. */
    private replacedSince(t: Turn, generation: number): boolean {
        return !t.applying || generation !== this.generation || !this.ready;
    }

    /** Changes a turn did not get to apply go back to wait for the next turn, under any newer ones. */
    private restore(changes: Changes): void {
        if (changes.model !== undefined && this.pending.model === undefined) {
            this.pending.model = changes.model;
        }
        if (changes.effort !== undefined && this.pending.effort === undefined) {
            this.pending.effort = changes.effort;
        }
    }

    /** Waits for the credential check, and for the next one when a --resume id Claude does not know starts another. */
    private async started(): Promise<void> {
        for (;;) {
            const s = this.starting;
            await s;
            if (this.starting === s) {
                return;
            }
        }
    }

    /** A stop ends what runs when it arrives, or nothing: it is never kept for a later turn. */
    private stop(turn: number): void {
        const t = this.open;
        if (t === undefined && turn === this.lastTurn) {
            this.stopOwn();
            return;
        }
        if (t?.turn !== turn || t.stopping) {
            return;
        }
        t.stopping = true;
        this.cancelAsk();
        if (!t.pushed || (t.message !== undefined && this.prompts.withdraw(t.message))) {
            // The prompt never reached the query: nothing runs, nothing to interrupt.
            this.finish(t, 'stopped');
            return;
        }
        const harness = this.harness;
        if (harness === undefined) {
            return;
        }
        this.interrupting = turn;
        const generation = this.generation;
        const gone = this.replaced;
        const answered = harness.interrupt();
        // The next turn's start waits behind this, so the interrupt cannot land in it.
        this.enqueue(async () => {
            try {
                await Promise.race([answered, gone]);
            } catch (e) {
                if (generation === this.generation && this.interrupting === turn) {
                    this.fail(`Claude did not stop the turn: ${message(e)}`);
                }
                return;
            }
            if (generation === this.generation && this.interrupting === turn && !this.ended) {
                this.interrupting = 0;
                this.record('answered');
            }
        });
    }

    private lastSteer = 0;
    private reported = '';                       // the open turn's queue as last written, to write only a change

    /**
     * A message the server wrote into turn `turn` (docs/driver-protocol.md, "Steering a turn"). One for a turn already
     * ended or being stopped crossed its end on the way, and is ignored. One for a turn never sent, or whose id is not
     * above the last, is the server's bug: refused (sequence rule 4).
     */
    private steer(turn: number, id: number, text: string): void {
        if (turn > this.lastTurn || id <= this.lastSteer) {
            this.refuse(turn > this.lastTurn ? `steer ${id} for turn ${turn}, which was never sent`
                : `steer ${id} does not follow steer ${this.lastSteer}`, turn);
            return;
        }
        this.lastSteer = id;
        const t = this.open;
        if (t?.turn !== turn || t.stopping || this.ended) {
            return;
        }
        if (isGoalCommand(text)) this.goalAsked = true;
        const st: Steering = { id, text, uuid: randomUUID(), pushed: false, taken: false };
        t.steers.push(st);
        this.queueReport(t);
        if (namesIncoming(text)) {
            // An image pasted while the AI works goes in with its message as an image, as a prompt's does: read and
            // fitted first, the steers after it waiting so the order holds. One the turn outlives waits on the server.
            st.preparing = true;
            void promptImages(text, this.args.cwd, this.host.files, this.host.scaler)
                .catch((): PromptImages => ({ blocks: [], attached: [], refused: [], scaled: [] }))
                .then((images) => {
                    st.preparing = false;
                    for (const why of images.refused)
                        this.error(`a pasted image was not given to Claude as an image: ${why}`, 'the AI was told its path and why', 'other');
                    st.text = promptText(text, images);
                    st.images = images.blocks;
                    this.pushSteers(t);
                });
        }
        this.pushSteers(t);
    }

    /** The turn's steers not yet pushed go into the query, once its own prompt is in (none for a wake's turn). */
    private pushSteers(t: Turn): void {
        if (!t.pushed || t.own === 'first' || t.stopping || this.open !== t || this.ended) {
            return;
        }
        for (const st of t.steers) {
            if (st.preparing === true) break;
            if (!st.pushed && !st.taken) {
                st.message = this.prompts.push(st.text, st.images ?? [], st.uuid);
                st.pushed = true;
            }
        }
    }

    /** Claude took in a steer: its command_lifecycle `started` (or `completed`), or a message whose user_message_uuids
     * names it (recorded: test/fixtures/claude-2.1.322-steer-fold.jsonl). */
    private steersTaken(m: SDKMessage): void {
        const t = this.open;
        if (t === undefined || t.steers.length === 0) {
            return;
        }
        const o = m as { type?: unknown; state?: unknown; command_uuid?: unknown; user_message_uuids?: unknown };
        const uuids = o.type === 'command_lifecycle' && (o.state === 'started' || o.state === 'completed')
            && typeof o.command_uuid === 'string' ? [o.command_uuid]
            : Array.isArray(o.user_message_uuids) ? o.user_message_uuids.filter((u): u is string => typeof u === 'string') : [];
        let changed = false;
        for (const st of t.steers) {
            if (st.pushed && !st.taken && uuids.includes(st.uuid)) {
                st.taken = true;
                delete st.message;
                changed = true;
            }
        }
        if (changed) {
            this.queueReport(t);
        }
    }

    /** Writes the turn's queue when it changed: the steers Claude has not taken in, oldest first. */
    private queueReport(t: Turn): void {
        const ids = t.steers.filter((st) => !st.taken).map((st) => st.id);
        const key = `${String(t.turn)}:${ids.join(',')}`;
        if (key !== this.reported) {
            this.reported = key;
            this.write({ kind: 'queue', turn: t.turn, steer: ids, follow_up: [] });
        }
    }

    /** Steers the query has not read yet are taken back: they wait again on the server, as never given to Claude.
     * Whether any it read is still to be taken in. */
    private withdrawSteers(t: Turn): boolean {
        for (const st of t.steers) {
            if (st.pushed && !st.taken && st.message !== undefined && this.prompts.withdraw(st.message)) {
                st.pushed = false;
                delete st.message;
            }
        }
        return t.steers.some((st) => st.pushed && !st.taken);
    }

    /**
     * A stop of the last turn with no turn open, which the server sends while the driver reports child agents or busy
     * (docs/driver-protocol.md, "Waking the AI", Stop): every counted task is stopped (each then ends with its
     * notification, status stopped, and no turn follows one: recorded), and a turn Claude runs of its own is
     * interrupted. Closing the harness would not do: a background shell outlives its process (recorded).
     */
    private stopOwn(): void {
        const harness = this.harness;
        if (harness === undefined || this.ended || !this.ready) return;
        for (const id of this.children.keys()) {
            void harness.stopTask?.(id).catch((e: unknown) => { this.host.log(`nexus-claude-driver: Claude did not stop task ${id}: ${message(e)}`); });
        }
        if (this.claudeTurn) {
            this.quelled = true;            // the person stopped it: what it wrote wakes nothing
            void harness.interrupt().catch((e: unknown) => { this.host.log(`nexus-claude-driver: Claude did not stop its own turn: ${message(e)}`); });
        }
    }

    private settings(m: Settings): void {
        const changes: Changes = {};
        if (m.model !== undefined) {
            changes.model = m.model;
            this.pending.model = m.model;
        }
        if (m.effort !== undefined) {
            if (isEffortLevel(m.effort)) {
                changes.effort = m.effort;
                this.pending.effort = m.effort;
            } else {
                this.error(`effort ${m.effort} is not a level Claude has; the effort stays as it was`,
                    `choose one of ${kEffortLevels.join(', ')}`, 'other');
            }
        }
        this.record('settings', { changes });
    }

    /**
     * Model and effort changes, before the prompt of the turn they apply from; `inUse` already holds them, and a value
     * Claude refuses goes back to the one before.
     */
    private async apply(changes: Changes, before: Changes, t: Turn): Promise<void> {
        const harness = this.harness;
        if (harness === undefined) {
            return;
        }
        if (changes.model !== undefined) {
            try {
                await harness.setModel(changes.model === '' ? undefined : changes.model);
                t.revertTo = { model: before.model };
            } catch (e) {
                this.modelBack(before.model);
                this.error(`Claude did not take the model ${changes.model}: ${message(e)}; the model stays as it was`,
                    'choose a model Claude has', 'harness');
            }
        }
        if (changes.effort !== undefined) {
            try {
                await harness.applyFlagSettings({ effortLevel: changes.effort });
            } catch (e) {
                if (before.effort === undefined) {
                    delete this.inUse.effort;
                } else {
                    this.inUse.effort = before.effort;
                }
                this.error(`Claude did not take the effort ${changes.effort}: ${message(e)}; the effort stays as it was`,
                    `choose one of ${kEffortLevels.join(', ')}`, 'harness');
            }
        }
    }

    // ---- From the harness ----

    /** `replay`: a message held for a wake's turn, read again when that turn opens; Claude's state was taken from it as
     * it came (live). */
    private take(m: SDKMessage, replay = false): void {
        if (this.ready && 'session_id' in m && typeof m.session_id === 'string') {
            this.reportSession(m.session_id);
        }
        const requested = this.claudeTurn;     // a request of this turn was seen before this message
        if (!replay) {
            this.goalSaid(m);
            this.steersTaken(m);
            // Claude's own state, as it comes: a request of the main thread begins (it takes what is queued), or its
            // turn ends. A result with results still queued means Claude begins a turn of its own next: busy now,
            // before the done of a Nexus turn it may close (recorded: the shell ends while the last request runs).
            if (m.type === 'system' && m.subtype === 'status' && m.status === 'requesting') {
                this.queued = false;
                this.claudeTurn = true;
            } else if (m.type === 'result') {
                this.claudeTurn = false;
            }
            this.syncBusy();
        }
        // A turn of Claude's own that the person stopped (stopOwn) wakes nothing, up to its result.
        const quelled = this.quelled;
        if (m.type === 'result' && !replay) this.quelled = false;
        // A turn's own messages, with no Nexus turn open: Claude began a turn itself, to give the AI its background
        // agents' results; it wakes the AI, once, and waits for the turn that opens (send).
        const turnMessage = m.type === 'result' || ((m.type === 'stream_event' || m.type === 'assistant') && m.parent_tool_use_id === null);
        if (turnMessage && this.held !== undefined) {
            this.held.push(m);
            return;
        }
        // Not before the first turn (no agent ran), nor while an interrupt has not answered: what Claude writes then
        // may still be the stopped turn's, and is dropped; so is a turn of Claude's own that the person stopped
        // (stopOwn), up to its result.
        if (turnMessage && this.open === undefined && this.ready && !this.ended
            && this.interrupting === 0 && this.lastTurn > 0 && !quelled) {
            this.wake(m, replay, requested);
            return;
        }
        switch (m.type) {
            case 'system': {
                const before = this.children.size;
                // A child agent, or another task (a shell) once it runs in the background; never an ambient
                // (housekeeping) task, which the SDK says is no activity (models/ClaudeChildAgents.tla). The SDK sets
                // is_backgrounded only for agents and shells (sdk.d.ts SDKTaskStartedMessage: "Set for local_agent and
                // local_bash tasks"); a task started without it (a Monitor watching a log or a remote run, a workflow)
                // runs on past the call that started it, so it counts as a background command until its notification:
                // the AI shows working while it waits, a quiet point waits for it, and an end stops it (2026-12-02:
                // Monitors were cut by restarts with nothing counted).
                if (m.subtype === 'task_started' && m.ambient !== true) {
                    const agent = m.task_type === 'local_agent' || Boolean(m.subagent_type) || Boolean(m.spawn_depth);
                    // An agent's description is its own (the Agent tool requires one); a shell's only where its call named one.
                    // Else what it is and the program it runs (programLabel): never the command Claude labels it with.
                    const workflow = m.task_type === 'local_workflow';
                    const label = workflow ? workflowLabel(m.workflow_name, oneLine(m.description))
                        : agent || (m.tool_use_id !== undefined && this.explicit.has(m.tool_use_id))
                        ? oneLine(m.description) : programLabel(m.description);
                    if (workflow) this.workflows.set(m.task_id, {name: oneLine(m.workflow_name ?? '') || 'workflow', agents: []});
                    else this.workflows.delete(m.task_id);
                    if (m.tool_use_id !== undefined) this.explicit.delete(m.tool_use_id);
                    if (m.tool_use_id !== undefined) this.taskTools.set(m.task_id, m.tool_use_id);
                    this.foreground.delete(m.task_id);
                    this.background.delete(m.task_id);
                    if (m.parent_task_id) this.nested.add(m.task_id); else this.nested.delete(m.task_id);
                    if (agent || m.is_backgrounded === true || (m.is_backgrounded === undefined && m.task_type !== 'local_bash')) {
                        this.children.set(m.task_id, m.run_id);
                        this.described.set(m.task_id, (agent ? 'a' : 'c') + oneLine(m.description));
                        this.labels.set(m.task_id, label);
                        if (m.is_backgrounded === true && !this.nested.has(m.task_id)) this.background.add(m.task_id);
                    } else {
                        this.children.delete(m.task_id);
                        this.foreground.set(m.task_id, m.run_id);
                        // Kept for the moment it moves to the background: its label then (writeChildren).
                        this.labels.set(m.task_id, label);
                    }
                } else if (m.subtype === 'task_updated' && m.patch.is_backgrounded === true) {
                    // A foreground task moved to the background: it now outlives the turn.
                    if (this.foreground.has(m.task_id) && (!m.run_id || this.foreground.get(m.task_id) === m.run_id)) {
                        this.children.set(m.task_id, this.foreground.get(m.task_id));
                        this.described.set(m.task_id, 'c' + m.task_id);
                        this.foreground.delete(m.task_id);
                    }
                    if (this.children.has(m.task_id) && (!m.run_id || this.children.get(m.task_id) === m.run_id)
                        && !this.nested.has(m.task_id)) {
                        this.background.add(m.task_id);
                    }
                } else if (m.subtype === 'task_notification') {
                    if (this.foreground.get(m.task_id) === m.run_id || !m.run_id) this.foreground.delete(m.task_id);
                    if ((!m.run_id || this.children.get(m.task_id) === m.run_id) && this.children.delete(m.task_id)) {
                        const said = this.described.get(m.task_id) ?? 'a';
                        const name = said.length > 1 ? said.slice(1) : m.task_id;
                        this.finished.push(`${name}: ${oneLine(m.summary) || m.status}`);
                        if (said.startsWith('c')) this.commands++;
                        this.described.delete(m.task_id);
                        // Its end reaches the AI: in the request running now, the next one, or a turn Claude begins
                        // for it. A stopped task's does not (recorded: no turn follows a stopped shell).
                        if (this.background.delete(m.task_id) && m.status !== 'stopped') this.queued = true;
                    }
                    if (!this.children.has(m.task_id) && !this.foreground.has(m.task_id)) {
                        this.nested.delete(m.task_id);
                        this.labels.delete(m.task_id);
                        this.workflows.delete(m.task_id);
                        this.taskTools.delete(m.task_id);
                    }
                } else if (m.subtype === 'task_progress') {
                    // A workflow's agents, as its progress says them (workflows.ts): written when what the line says
                    // changes.
                    const workflow = this.workflows.get(m.task_id);
                    const agents = runningWorkflowAgents((m as {workflow_progress?: unknown}).workflow_progress);
                    if (workflow !== undefined && agents !== undefined && this.children.has(m.task_id)) {
                        workflow.agents = agents;
                        const all = this.childEntries();
                        const entries = all.slice(0, 1024);
                        if (all.length !== this.writtenCount
                            || entries.map((e) => cut(e.label, 120)).join('\n') !== this.writtenLabels
                            || entries.map((e) => cut(e.model, 120)).join('\n') !== this.writtenModels) this.writeChildren();
                    }
                } else if (m.subtype === 'background_tasks_changed') {
                    // The SDK's level: every live background task, to replace our set with (sdk.d.ts
                    // SDKBackgroundTasksChangedMessage), so a missed task_notification never holds the AI working or a
                    // drain open (cold review 2026-12-02: a Monitor that never ends). A background task we count that
                    // the level leaves out has ended; one in it we never saw start is counted. A foreground agent is
                    // not in the level and is left as it is. Ambient tasks are no activity.
                    const level = new Map(m.tasks.filter((t) => t.ambient !== true).map((t) => [t.task_id, t]));
                    for (const id of [...this.children.keys()]) {
                        const command = this.described.get(id)?.startsWith('c') ?? false;
                        if (level.has(id) || !(command || this.background.has(id))) continue;
                        this.children.delete(id);
                        this.described.delete(id);
                        this.background.delete(id);
                        this.nested.delete(id);
                        this.labels.delete(id);
                        this.workflows.delete(id);
                        this.taskTools.delete(id);
                    }
                    for (const [id, t] of level) {
                        if (this.children.has(id)) continue;
                        const agent = t.task_type === 'local_agent' || Boolean(t.subagent_type);
                        this.foreground.delete(id);
                        this.children.set(id, t.run_id);
                        this.described.set(id, (agent ? 'a' : 'c') + oneLine(t.description));
                        // An agent's description is its own label; a shell's only where a call named those words, else
                        // the one its start gave, else what it is and the program it runs (programLabel; who).
                        const words = oneLine(t.description);
                        if (t.task_type === 'local_workflow') {
                            if (!this.labels.get(id)) this.labels.set(id, workflowLabel(undefined, words));
                            if (!this.workflows.has(id)) this.workflows.set(id, {name: words || 'workflow', agents: []});
                        } else if (agent || this.explicitWords.has(words)) this.labels.set(id, words);
                        else if (!this.labels.get(id)) this.labels.set(id, programLabel(words));
                        if (t.parent_task_id) this.nested.add(id); else this.background.add(id);
                    }
                }
                this.compaction(m);
                // Rising before falling: the server never reads a count of zero ahead of the busy that follows it.
                this.syncBusy();
                if (this.children.size !== before) this.writeChildren();
                if (m.subtype === 'init') {
                    this.applyPrimaryModel((m as { model?: unknown }).model);
                }
                if (m.subtype === 'init' && m.apiKeySource !== 'none') {
                    this.write({ kind: 'credential', billing: 'api-key', ...(this.plan === '' ? {} : { plan: this.plan }) });
                    this.refuseCredential(`Claude started a turn billing an API key (apiKeySource ${m.apiKeySource}), not the subscription login; nexus runs Claude only on a subscription`,
                        `remove the API key Claude finds (an apiKeyHelper in the account's settings), then ${tokenFix(this.args)}`);
                    this.record('refused');
                }
                return;
            }
            case 'rate_limit_event': {
                const info = m.rate_limit_info;
                const fable = String(info.rateLimitType) === 'seven_day_fable';
                const minutes = info.rateLimitType === 'five_hour' ? 300 : info.rateLimitType === 'seven_day' || fable ? 10080 : 0;
                if (minutes && typeof info.utilization === 'number' && info.utilization >= 0 && info.utilization <= 1) {
                    this.write({kind: 'quota', minutes, ...(fable ? {model: 'Fable'} : {}), used_percent: Math.round(info.utilization * 100)});
                    this.recordQuota(minutes, info.utilization * 100, fable ? 'Fable' : undefined);
                }
                const turn = this.current();
                if (turn && info.status === 'rejected') {
                    // Only turn failures consume this observation. Service throttling and quota warnings do not move accounts.
                    const window: string = info.rateLimitType ?? '';
                    if (window === 'seven_day_fable') turn.rejectedLimit = 'model-limit';
                    else if (window === 'five_hour' || window === 'seven_day') turn.rejectedLimit = 'usage-limit';
                    else if (window) turn.rejectedLimit = 'rate-limit';
                    // When the credits come back, only as Claude says it: the window's own reset time, or none.
                    const resets = info.resetsAt;
                    if (typeof resets === 'number' && Number.isSafeInteger(resets) && resets > 0) turn.rejectedResetsAt = resets;
                    else delete turn.rejectedResetsAt;
                }
                if (info.isUsingOverage === true || info.overageInUse === true) {
                    this.extraUsage();
                }
                return;
            }
            case 'stream_event':
                if (m.parent_tool_use_id === null) {
                    this.streamEvent(m.event);
                }
                return;
            case 'assistant':
                if (m.parent_tool_use_id === null) {
                    this.assistant(m);
                } else if (typeof (m.message as {model?: unknown}).model === 'string'
                    && (m.message as {model: string}).model !== ''
                    && this.toolModels.get(m.parent_tool_use_id) !== (m.message as {model: string}).model) {
                    // A sub-agent's own message: the model it runs (/agents), told once it changes what was said.
                    this.toolModels.set(m.parent_tool_use_id, (m.message as {model: string}).model);
                    if (this.toolModels.size > 256) this.toolModels.delete(this.toolModels.keys().next().value ?? '');
                    const models = this.childEntries().slice(0, 1024).map((e) => cut(e.model, 120));
                    if (models.join('\n') !== this.writtenModels) this.writeChildren();
                }
                return;
            case 'result':
                this.result(m);
                return;
            default:
                return;
        }
    }

    /** The open turn, if its prompt is in the query; messages for no such turn (a turn's trailers) are dropped. */
    private current(): Turn | undefined {
        const t = this.open;
        return t?.pushed === true ? t : undefined;
    }

    private streamEvent(e: Extract<SDKMessage, { type: 'stream_event' }>['event']): void {
        const t = this.current();
        if (t === undefined) {
            return;
        }
        if (e.type === 'message_start') {
            this.messageId = e.message.id;
        } else if (e.type === 'content_block_delta' && e.delta.type === 'text_delta') {
            t.streamed.add(this.messageId);
            if (this.text(t, e.delta.text)) {
                this.record('delta');
            }
        } else if (e.type === 'message_stop') {
            // A content_block_stop is not the reply's end. Claude closes a block mid-word and the next
            // block continues it; text-end on that stop stores a second entry and the window draws a
            // paragraph gap. The block stays open until message_stop, a tool, or the turn's end.
            this.closeText(t);
            this.record('block-end');
        }
    }

    private messageId = '';

    private assistant(m: SDKAssistantMessage): void {
        // The tool calls that named their own description, turn or none (a background shell's call may come in a turn
        // Claude began itself): a shell task's label only then (task_started, labels).
        for (const b of m.message.content) {
            if (b.type !== 'tool_use') continue;
            const input: unknown = b.input;
            // The model an Agent call names (/agents), until the agent's own messages say which it runs.
            if (typeof input === 'object' && input !== null && 'model' in input && typeof input.model === 'string'
                && input.model !== '' && !this.toolModels.has(b.id)) {
                this.toolModels.set(b.id, input.model);
                if (this.toolModels.size > 256) this.toolModels.delete(this.toolModels.keys().next().value ?? '');
            }
            // The effort an Agent call names (/agents): Claude Code reports none of a sub-agent's own.
            if ((b.name === 'Agent' || b.name === 'Task') && typeof input === 'object' && input !== null
                && 'effort' in input && typeof input.effort === 'string' && input.effort !== '') {
                this.toolEfforts.set(b.id, input.effort);
                if (this.toolEfforts.size > 256) this.toolEfforts.delete(this.toolEfforts.keys().next().value ?? '');
            }
            if (typeof input === 'object' && input !== null && 'description' in input
                && typeof input.description === 'string' && input.description.trim() !== '') {
                this.explicit.add(b.id);
                if (this.explicit.size > 256) this.explicit.delete(this.explicit.values().next().value ?? '');
                this.explicitWords.add(oneLine(input.description));
                if (this.explicitWords.size > 256) this.explicitWords.delete(this.explicitWords.values().next().value ?? '');
            }
        }
        const t = this.current();
        if (t === undefined) {
            return;
        }
        if (m.error !== undefined) {
            const said = m.message.content.flatMap((b) => (b.type === 'text' ? [b.text] : [])).join(' ');
            t.failure = failure(m.error, said, this.args, this.host.now?.() ?? Date.now(),
                this.host.timeZone ?? Intl.DateTimeFormat().resolvedOptions().timeZone);
            this.record('assistant-error', { code: traceFailure(t.failure) });
            return;
        }
        const msg = m.message as { id?: unknown; model?: unknown; usage?: unknown };
        this.applyPrimaryModel(msg.model);
        if (typeof msg.usage === 'object' && msg.usage !== null) {
            const u = msg.usage as Record<string, unknown>;
            const inp = wholeCount(u['input_tokens']);
            const out = wholeCount(u['output_tokens']);
            const read = wholeCount(u['cache_read_input_tokens']);
            const write = wholeCount(u['cache_creation_input_tokens']);
            if (inp !== undefined || out !== undefined || read !== undefined || write !== undefined) {
                this.meterContextUsed = (inp ?? 0) + (read ?? 0) + (write ?? 0) + (out ?? 0);
            }
            if (typeof msg.id === 'string' && msg.id !== '' && (inp !== undefined || out !== undefined)) {
                this.meterTurnMessages.set(msg.id, {
                    input: inp ?? 0,
                    output: out ?? 0,
                    cachedRead: read ?? 0,
                    cachedWrite: write ?? 0,
                });
            }
        }
        for (const b of m.message.content) {
            if (b.type === 'text' && !t.streamed.has(m.message.id)) {
                this.text(t, b.text);
                this.closeText(t);
                this.record('block-text');
            } else if (b.type === 'tool_use' || b.type === 'server_tool_use' || b.type === 'mcp_tool_use') {
                if (b.name === 'mcp__nexus__nexus_bus_send' || b.name === 'nexus_bus_send') continue;
                this.closeText(t);
                const name = cut(oneLine(b.name), 200) || 'tool';
                this.write({ kind: 'tool', turn: t.turn, name, summary: toolSummary(b.name, b.input) });
                this.record('tool');
            }
        }
    }

    /**
     * A piece of text: whole characters only, a high surrogate at its end held for the next piece. Whether anything
     * was written.
     */
    private text(t: Turn, delta: string): boolean {
        let s = t.held + delta;
        t.held = '';
        if (isHighSurrogate(s.charCodeAt(s.length - 1))) {
            t.held = s.slice(-1);
            s = s.slice(0, -1);
        }
        const wrote = s !== '';
        while (s !== '') {
            let n = Math.min(s.length, kMaxDelta);
            if (n < s.length && isHighSurrogate(s.charCodeAt(n - 1))) {
                n--;
            }
            t.textOpen = true;
            this.write({ kind: 'text', turn: t.turn, delta: whole(s.slice(0, n)) });
            s = s.slice(n);
        }
        return wrote;
    }

    private closeText(t: Turn): void {
        if (t.held !== '') {
            const held = t.held;
            t.held = '';
            t.textOpen = true;
            this.write({ kind: 'text', turn: t.turn, delta: whole(held) });
        }
        if (t.textOpen) {
            t.textOpen = false;
            this.write({ kind: 'text-end', turn: t.turn });
        }
    }

    private result(r: SDKResultMessage): void {
        const t = this.current();
        if (t === undefined) {
            this.host.log(`nexus-claude-driver: a result (${r.subtype}) with no turn running, dropped`);
            return;
        }
        if (Number.isFinite(r.total_cost_usd) && r.total_cost_usd > 0) {
            this.cost = r.total_cost_usd;
        }
        this.recordResultMeter(r);
        if (t.own === 'first' && !t.stopping) {
            // Claude's own turn ended inside a send that crossed the wake: now that send's prompt.
            this.closeText(t);
            delete t.own;
            delete t.failure;
            delete t.rejectedLimit;
            delete t.rejectedResetsAt;
            t.pushed = false;
            t.taken = false;
            t.streamed = new Set();
            this.record('own-end');
            this.enqueue(() => this.begin(t));
            return;
        }
        const ok = r.subtype === 'success' && !r.is_error;
        if (ok && !t.stopping && t.failure === undefined && this.withdrawSteers(t)) {
            // A steer Claude read but has not taken in: Claude runs it right after this result, as a run of this
            // same turn (recorded: test/fixtures/claude-2.1.322-steer-boundary.jsonl), so the turn stays open for it.
            this.closeText(t);
            t.streamed = new Set();
            return;
        }
        const said = (r.subtype === 'success' ? [r.result] : r.errors).join('; ');
        const lost = !ok && isSessionNotFound(said);
        this.resultOf(t, r, ok, said, lost);
        this.record('result', { kind: ok ? 'ok' : lost ? 'lost' : 'error',
            rejectedLimit: t.rejectedLimit });
    }

    private resultOf(t: Turn, r: SDKResultMessage, ok: boolean, said: string, lost: boolean): void {
        if (t.stopping) {
            this.finish(t, 'stopped', r, lost);
            return;
        }
        if (ok && t.failure === undefined) {
            this.finish(t, 'ok', r);
            return;
        }
        if (t.failure === undefined && lost && this.resumeLost(said)) {
            return;
        }
        const f: Failure = t.failure ?? {
            cause: `Claude ended the turn with an error (${r.subtype}): ${said || 'no cause given'}`,
            code: 'harness' as const,
            fix: kFixAgain,
        };
        if (t.rejectedLimit && (!t.failure || f.rateLimited) && f.code !== 'model-limit') {
            f.code = t.rejectedLimit;
        }
        if (t.failure?.model === true && t.revertTo !== undefined) {
            // The model this turn changed to cannot run: the one before comes back from the next turn.
            const back = t.revertTo.model ?? this.args.model ?? '';
            this.restore({ model: back });
            this.modelBack(t.revertTo.model);
            f.cause += `; the model goes back to ${back === '' ? 'Claude\'s default' : back} from the next turn`;
        }
        this.closeText(t);
        if (f.code === 'no-credential') {
            this.refuseCredential(f.cause, f.fix);
            return;
        }
        // An out-of-credits limit says when the credits come back, if Claude said it (docs/driver-protocol.md resets_at):
        // the rejected window's own reset time, else the one its error message names in words. A throttle says when to come
        // back only from its own rejected window's reset time, never a guess.
        const resets = f.code === 'usage-limit'
            ? (t.rejectedLimit === 'usage-limit' ? t.rejectedResetsAt : undefined) ?? f.resetsAt
            : f.code === 'rate-limit' && t.rejectedLimit === 'rate-limit' ? t.rejectedResetsAt : undefined;
        this.error(f.cause, f.fix, f.code, t.turn, resets);
        this.finish(t, 'error', r, lost);
    }

    private secret(m: SecretAnswer): void {
        const open = this.asking;
        if (open?.ask === m.ask) {
            this.asking = undefined;
            open.resolve(m.outcome === 'stored' ? 'stored' : `refused: ${m.reason ?? 'unknown'}`);
        }
        this.record('secret', { ask: m.ask });
    }

    /**
     * The AI's nexus_ask_secret(account, what, why) tool (docs/secrets.md). Checked locally first so a malformed AI
     * argument never writes a line the server refuses; then gated on an active turn and a server offering "secrets".
     */
    private askSecret(generation: number, account: string, what: string, why: string): Promise<string> {
        if (!isAccountName(account)) {
            return Promise.resolve('refused: malformed (account must be 1 to 64 letters, digits, -, _ or ., not starting with . or -)');
        }
        if (!isAccountName(what)) {
            return Promise.resolve('refused: malformed (what must be a secret file name of 1 to 64 letters, digits, -, _ or ., not starting with . or -)');
        }
        if (!isSecretWhy(why)) {
            return Promise.resolve('refused: malformed (why must be one line of at most 200 UTF-8 bytes with no control, bidirectional or zero-width characters)');
        }
        const t = this.current();
        if (this.ended || !this.ready || generation !== this.generation || t === undefined) {
            return Promise.resolve('refused: cancelled');
        }
        if (t.stopping) {
            this.record('ask-refused');
            return Promise.resolve('refused: cancelled');
        }
        if (!this.secrets) {
            this.record('ask-refused');
            return Promise.resolve('refused: no-client');
        }
        if (this.asking !== undefined) {
            this.record('ask-refused');
            return Promise.resolve('refused: busy');
        }
        const ask = ++this.asks;
        return new Promise<string>((resolve) => {
            this.asking = { ask, resolve };
            this.write({ kind: 'ask-secret', ask, account, what, why });
            this.record('ask');
        });
    }

    private async askVaultSecret(generation: number, name: string): Promise<string> {
        if (!/^[A-Za-z_][A-Za-z0-9_]{0,127}$/u.test(name)) {
            return 'refused: malformed (name must be 1 to 128 letters, digits or _, not starting with a digit)';
        }
        const t = this.current();
        if (this.ended || !this.ready || generation !== this.generation || t === undefined) {
            return 'cancelled';
        }
        if (t.stopping) {
            this.record('ask-refused');
            return 'cancelled';
        }
        if (!this.secrets) {
            this.record('ask-refused');
            return 'refused: no-client';
        }
        if (this.asking !== undefined) {
            this.record('ask-refused');
            return 'refused: busy';
        }
        const ask = ++this.asks;
        const answer = await new Promise<string>((resolve) => {
            this.asking = { ask, resolve };
            this.write({ kind: 'ask-secret', ask, account: '', what: name, why: '', vault: true });
            this.record('ask');
        });
        return answer === 'refused: cancelled' ? 'cancelled' : answer;
    }

    /**
     * What Claude said of its own goal (Claude Code 2.1.322, read from the build: its non-interactive /goal answers
     * "Goal set: <condition>", "Goal cleared: <condition>" or "No goal set", and anything else is why it did not take
     * it; an active_goal whose value is null says the goal was met and cleared), as a goal line for the server.
     */
    private goalSaid(m: SDKMessage): void {
        const said = m as { type?: string; subtype?: string; content?: unknown; value?: unknown };
        if (said.type === 'active_goal') {
            if (said.value === null) this.write({ kind: 'goal', state: 'cleared' });
            return;
        }
        if (said.type !== 'system' || said.subtype !== 'local_command_output' || typeof said.content !== 'string') return;
        const content = said.content.trim();
        if (content.startsWith('Goal set: ')) {
            this.goalAsked = false;
            this.write({ kind: 'goal', state: 'set', text: content.slice('Goal set: '.length) });
        } else if (content.startsWith('Goal cleared') || content === 'No goal set') {
            this.goalAsked = false;
            this.write({ kind: 'goal', state: 'cleared' });
        } else if (this.goalAsked) {
            this.goalAsked = false;
            this.write({ kind: 'goal', state: 'refused', cause: cut(content, 400) });
        }
    }

    private finish(t: Turn, outcome: 'ok' | 'stopped' | 'error', r?: SDKResultMessage, lost = false): void {
        // The first answer confirms this process's resume. A withdrawn prompt has no result, and a
        // missing session still needs recovery even when a stop took precedence over the error.
        if (r !== undefined && !lost) delete this.args.resume;
        this.cancelAsk();
        // A /goal steer the query never read goes back to the server, which sends it again as the next turn's prompt.
        const again = t.steers.some((st) => !st.pushed && isGoalCommand(st.text));
        if (this.goalAsked && !again) {
            // Never silent (docs/goals.md): a /goal Claude did not answer as its command was not taken as one.
            this.goalAsked = false;
            this.write({ kind: 'goal', state: 'refused', cause: outcome === 'ok'
                ? 'Claude ended the turn without running its /goal command, so no goal is set'
                : 'the turn that carried the /goal command ended before Claude ran it, so no goal is set' });
        }
        this.closeText(t);
        if (t.steers.length > 0) {
            // The queue is final: what the query never read waits again on the server; what Claude read reaches the AI
            // all the same (it survives an interrupt, and Claude runs it next as a turn of its own), so it is taken.
            this.withdrawSteers(t);
            for (const st of t.steers) {
                if (st.pushed) st.taken = true;
            }
            this.queueReport(t);
        }
        this.restore(t.changes);
        t.changes = {};
        this.open = undefined;
        // Work of Claude's own that outlives the turn is said before the turn's end, so the server never shows the AI
        // waiting for input in between.
        this.syncBusy();
        const done: DriverMessage = { kind: 'done', turn: t.turn, outcome };
        if (this.cost !== undefined) {
            done.session_cost_usd = this.cost;
        }
        if (r !== undefined) {
            const u = r.usage;
            const usage: Usage = {};
            const put = (key: keyof Usage, v: unknown): void => {
                if (typeof v === 'number' && Number.isSafeInteger(v) && v >= 0) {
                    usage[key] = v;
                }
            };
            put('input_tokens', u.input_tokens);
            put('output_tokens', u.output_tokens);
            put('cache_read_tokens', u.cache_read_input_tokens);
            put('cache_write_tokens', u.cache_creation_input_tokens);
            if (Object.keys(usage).length > 0) {
                done.usage = usage;
            }
        }
        this.write(done);
        // Let the caller finish recording the step that wrote done before the sweep writes its own
        // ledger request. A newer turn starts its own sweep (docs/coming-back.md).
        queueMicrotask(() => {
            if (!this.ended && this.lastTurn === t.turn) this.jobSweeper.kick();
        });
        this.reportTitle();
    }
}

/** How to give the account a new subscription login (account.ts). */
function tokenFix(args: Arguments): string {
    // A verified login is renewed by the server: a refused token is renewed at once, and the turn can be sent again.
    if (args.verified) return `Send it again: nexus renews ${args.account}'s login and starts Claude on the new token. `
        + `If nexus asks for a sign-in, sign in to ${args.account} with ${args.verified.email}.`;
    const account = args.account;
    const dir = `~/.nexus/server/accounts/${account}`;
    return `make a new token with \`CLAUDE_CONFIG_DIR=${dir} claude setup-token\` on the subscription account, and save it, `
        + `alone on one line, to ${dir}/${kTokenFile} with mode 0600`;
}

function traceFailure(f: Failure | undefined): DriverState['failure'] {
    if (!f) return 'none';
    if (f.code === 'usage-limit' || f.code === 'model-limit' || f.code === 'no-credential' || f.code === 'unreachable') return f.code;
    return f.rateLimited ? 'rate-limit' : 'harness';
}

/** The failure an assistant message's error code names. */
function failure(code: NonNullable<SDKAssistantMessage['error']>, said: string, args: Arguments, nowMs: number,
    zone: string): Failure {
    const detail = said === '' ? code : `${code}: ${said}`;
    switch (code) {
        case 'authentication_failed': {
            // Claude could not reach Anthropic to check its login: no lost login (reach.ts). A harness failure, which
            // the server retries; the login and its token stay.
            const network = networkSign(said);
            if (network !== undefined) {
                return { cause: `Can't reach Anthropic (${network}), so Claude's login could not be checked. It is kept, and nexus tries again once Anthropic answers (${detail})`,
                    code: 'unreachable', fix: 'nothing to do: the login is kept, and nexus tries again once Anthropic answers' };
            }
            return { cause: `Claude's login cannot be used (${detail})`, code: 'no-credential',
                fix: tokenFix(args) };
        }
        case 'oauth_org_not_allowed':
        case 'account_on_hold':
        case 'verification_required':
        case 'billing_error':
            return { cause: `Claude's login cannot be used (${detail})`, code: 'no-credential',
                fix: tokenFix(args) };
        case 'rate_limit': {
            // Older SDKs only give the scope in the provider's typed error message.
            const fable = /\bfable(?:['’]s)?(?: usage| weekly| credit)? limits?\b|\bout of fable\b|\blimit (?:reached )?for (?:claude[- ])?fable\b/i.test(said);
            // "You're out of usage credits. Switch to another model to continue." (Claude, 2026-12-02, on an account
            // with credits left on other models): the credits of the model in use ran out, not the account's. Another
            // model goes on, so it is a model limit (Glenn, 2026-12-02: "YOU ARE THE SAME ACCOUNT").
            const otherModel = /\bswitch to (?:another|a different) model\b/i.test(said);
            const accountQuota = /\b(?:weekly|session|subscription|five[- ]hour|5[- ]hour|usage) limit\b|\bout of (?:subscription |usage )?credits\b/i.test(said);
            const limit = fable || otherModel ? 'model-limit' : accountQuota ? 'usage-limit' : 'rate-limit';
            const resetsAt = limit === 'usage-limit' ? resetFromText(said, nowMs, zone) : undefined;
            return { cause: `Claude reported a rate limit (${detail})`, rateLimited: true, code: limit,
                fix: 'check the reported limit and reset time', ...(resetsAt === undefined ? {} : { resetsAt }) };
        }
        case 'model_not_found':
            return { cause: `Claude has no such model (${detail})`, code: 'harness', fix: 'choose a model Claude has', model: true };
        default:
            // An overloaded provider is a throttle like a rate limit: Claude's own program has already retried it, so
            // nexus-server does not try again on top (docs/driver-protocol.md rate-limit).
            if (/\boverloaded\b/i.test(said)) {
                return { cause: `Claude reported the provider overloaded (${detail})`, rateLimited: true,
                    code: 'rate-limit', fix: 'send the prompt again once the provider has recovered' };
            }
            return { cause: `Claude failed the turn (${detail})`, code: 'harness', fix: kFixAgain };
    }
}

interface TokenCounts {
    input: number;
    output: number;
    cachedRead: number;
    cachedWrite: number;
}

const kZeroTokens: TokenCounts = { input: 0, output: 0, cachedRead: 0, cachedWrite: 0 };

function wholeCount(v: unknown): number | undefined {
    return typeof v === 'number' && Number.isSafeInteger(v) && v >= 0 ? v : undefined;
}

function addTokenCounts(a: TokenCounts, b: TokenCounts): TokenCounts {
    return {
        input: Math.min(a.input + b.input, Number.MAX_SAFE_INTEGER),
        output: Math.min(a.output + b.output, Number.MAX_SAFE_INTEGER),
        cachedRead: Math.min(a.cachedRead + b.cachedRead, Number.MAX_SAFE_INTEGER),
        cachedWrite: Math.min(a.cachedWrite + b.cachedWrite, Number.MAX_SAFE_INTEGER),
    };
}

/** A fresh session id. */
/** A prompt that is Claude Code's own /goal command (docs/goals.md, "Per harness"). */
/**
 * What a new Claude process on the same conversation tells the AI with its next prompt, when the old one ran background
 * work (`commands` background commands, `agents` sub-agents) that ended with it: what stopped and `why`, and that
 * there was no restart (docs/driver-protocol.md, "Antigravity's parked host", for the same rule on every harness).
 */
export function stoppedNote(why: string, commands: number, agents: number): string {
    const count = (n: number, one: string): string => `${String(n)} ${one}${n === 1 ? '' : 's'}`;
    const parts = [...(commands > 0 ? [count(commands, 'background command')] : []),
        ...(agents > 0 ? [count(agents, 'sub-agent')] : [])];
    return `(nexus: ${parts.join(' and ')} of yours stopped: nexus started a new Claude process for this conversation `
        + `because ${why}, and what ran in the old one ended with it. There was no server restart; start again what you `
        + 'still need.)';
}

export function isGoalCommand(text: string): boolean {
    return text === '/goal' || text.startsWith('/goal ');
}

export function newSessionId(): string {
    return randomUUID();
}
