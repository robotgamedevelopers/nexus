----------------------------- MODULE WSecRetireSilent -----------------------------
\* Reversed witness: the server before a retired login was said. When an account's login is retired, its held value is
\* discarded with a log line alone: nothing in its asker's session, and an asker told "timeout" already hears nothing
\* more, so a value the person pasted goes unsaid. RetiredIsSaid must reject it.
EXTENDS MCSecrets

Silent(S, acct) == {}

BrokenSpec == Init /\ [][NextWith(Ask, Sync, Receive, Timeout, Restart) \/ RetryNext \/ DiskNext \/
                          \E acct \in Accounts : RetireWith(Silent, acct)]_vars
=============================================================================
