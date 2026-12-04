// Whether Claude's "authentication failed" is a lost login or a network that is not there: the twin of
// drivers/rpc/nexus_rpc/reach.py, for the Claude driver. Claude says authentication_failed for an answer of its API (a
// 401); when it could not reach Anthropic to refresh or check its login, the words it gives with it name the network
// cause (a DNS lookup, a refused connection), and that is no lost login: the turn fails as a harness failure the
// server retries, and the login stays. No probe here: Claude's own words carry the cause, and nothing else is read.

/** What a failed network says, in the words of Node, Go, Rust and the C library: the cause in a few words. */
const kSigns: readonly (readonly [RegExp, string])[] = [
    [/token may still be valid/i, 'the harness says its token may still be valid'],
    [/no such host|name or service not known|nodename nor servname|temporary failure in name resolution|getaddrinfo|ENOTFOUND|EAI_AGAIN|dns error|failed to lookup address|could not resolve host/i,
        'no DNS answer'],
    [/connection refused|ECONNREFUSED/i, 'connection refused'],
    [/network is unreachable|no route to host|ENETUNREACH|EHOSTUNREACH|network error|network is down|ENETDOWN/i,
        'the network is unreachable'],
    [/i\/o timeout|ETIMEDOUT|connection timed out|connect timeout/i, 'the connection timed out'],
];

/** The network cause `text` names, in a few words, or undefined. */
export function networkSign(text: string): string | undefined {
    for (const [pattern, words] of kSigns) {
        if (pattern.test(text)) return words;
    }
    return undefined;
}
