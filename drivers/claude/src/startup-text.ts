// The words the Claude driver adds to the AI's startup context itself (main.ts), named so the prefix measure
// (test/unit/prefix.test.ts) counts what is really sent. The launcher's text and the setup guide and file rule are
// the other parts (docs/accounts.md, "What an AI starts with").

/** Where the AI listens on the message bus: the hook to run under Monitor. */
export function busHookLine(bin: string, ai: string): string {
    return 'To listen on the message bus use Monitor with "' + bin + '" hook --as ' + ai + '. Keep the full output for delivery.';
}

export const kPeerLine = 'Peer messages arrive in chat. Use nexus_bus_send to send or reply as yourself. Keep routine sends and their receipts out of the conversation unless the person asks.';
