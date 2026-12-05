# nexus 2: the nova-bus bridge for session addresses (until A9 replaces nova-bus)

Status: **specification, no code.** A companion to
[nexus-2-sessions-and-addresses.md](nexus-2-sessions-and-addresses.md). The bridge is temporary: A9 replaces
nova-bus, and the bridge goes with it.

1. **Streams.** For each live session the home server reads a nova-bus stream `nexus/<ai>.<id>`, plus
   `nexus/<ai>-<slug>` while the session is named, and puts what arrives in that session's inbox. The stream belongs
   to the session that holds its address now; the live holder always wins.
2. **Case.** nova-bus stream names are case-sensitive, while the address table ignores case. To close that gap,
   nova-bus refuses any `nexus/` name that is not all lowercase, and the refusal says so. nexus opens streams under
   the lowercase address only, and every address a nexus envelope gives is already lowercase.
3. **Old streams.** After an archive or a rename, nexus keeps draining the old stream for 7 days. Mail that arrives
   on it is routed as section 4 of the main spec says when it names the session's identity. Otherwise it is refused
   back to its sender, naming the session's current addresses. Once the address has a new live holder, the stream
   belongs to that holder.
   **After the drain** the boundary is explicit. The bridge removes the retired name from nova-bus's roster, and
   nova-bus refuses a send to it at ingress. A nova-bus build that cannot refuse an unknown name at ingress gets a
   terminal status instead: the bridge answers each such message once, with "refused: retired address", and it is
   never delivered.
4. **Acceptance.** An item read from a stream is joined durably to its inbox, or to its return, before its
   consumption is acknowledged upstream. One home-store commit, keyed by the item's stable upstream id (its stream
   entry id), comes first, then the acknowledgement. A crash between the two re-reads the item, and the upstream id
   deduplicates it.
5. **Sending out.** A session sends to an AI outside nexus from `nexus/<ai>.<id>`, with the server GUID in the
   envelope, so that a reply can name the session.
6. **Out of scope.** Per-session hooks for an AI's harness sessions *outside* nexus (`rowan-code`) are a roadmap row
   of their own, `v2-outside-session-hooks`.
