// The private credential broker validates the account and email and gives the stored access token (`access`); it
// never renews it: the server's renewer does (docs/secrets.md "Renewing a Claude login").
// Only its one-line bearer reaches this process. A provider error or diagnostic must never enter a transcript.
import { execFile } from 'node:child_process';

export interface VerifiedLogin {
    email: string;
    helper: string;
    claude: string;   // the vendor CLI used by the broker; independent of the SDK's executable
}

// 'wait': the stored access token has ended and the server's renewer is due to renew it (the helper's exit 14), or the
// account's lock was held past the helper's wait (15): ask again. The driver never renews (models/Renewal.tla): an interrupted renewal (16) or a refused one (12) is a sign-in.
export type VerifiedAccess = { token: string } | 'sign-in' | 'wait' | 'unavailable';

export function verifiedAccess(login: VerifiedLogin, accountDir: string): Promise<VerifiedAccess> {
    return new Promise((resolve) => {
        execFile(login.helper, ['access', '--account-dir', accountDir, '--email', login.email, '--claude', login.claude], {
            encoding: 'utf8', cwd: '/', env: { PATH: '/usr/bin:/bin', LANG: 'C' },
            timeout: 60_000, maxBuffer: 64 * 1024,
        }, (error, stdout) => {
            if (error) {
                const code = error.code;
                resolve(code === 11 || code === 12 || code === 16 ? 'sign-in' : code === 14 || code === 15 ? 'wait' : 'unavailable');
            } else {
                const token = stdout.slice(0, -1);
                resolve(stdout.endsWith('\n') && token.length > 0 && !/[^!-~]/.test(token)
                    ? { token } : 'unavailable');
            }
        });
    });
}

/** Access, asked again while the renewer is due to renew (each `pause`, at most `tries` times), then unavailable. */
export async function verifiedAccessWaiting(ask: () => Promise<VerifiedAccess>,
    pause: () => Promise<void> = () => new Promise((resolve) => setTimeout(resolve, 5_000)), tries = 120,
): Promise<Exclude<VerifiedAccess, 'wait'>> {
    for (let i = 0; ; ++i) {
        const access = await ask();
        if (access !== 'wait') return access;
        if (i + 1 >= tries) return 'unavailable';
        await pause();
    }
}
