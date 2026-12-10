// Concurrent driver processes share this account's discovery. Each creates a uniquely named
// ticket, so removing a dead process's ticket can never release another process's lock.
import { randomUUID } from 'node:crypto';
import { execFileSync } from 'node:child_process';
import { mkdir, readdir, rename, rm, stat, writeFile } from 'node:fs/promises';
import { join } from 'node:path';
import { setTimeout as delay } from 'node:timers/promises';

// A PID can be recycled after an unclean exit. Check its OS start time only for old tickets.
// A live discovery may take as long as its provider needs without losing its ticket.
async function abandoned(path: string, pid: number): Promise<boolean> {
    try {
        process.kill(pid, 0);
    } catch (error) {
        return (error as NodeJS.ErrnoException).code === 'ESRCH';
    }
    try {
        const { mtimeMs } = await stat(path);
        if (Date.now() - mtimeMs < 60_000) return false;
        const started = execFileSync('/bin/ps', ['-p', String(pid), '-o', 'lstart='], {
            encoding: 'utf8', env: { LC_ALL: 'C', TZ: 'UTC' }, timeout: 1000, stdio: ['ignore', 'pipe', 'ignore'],
        });
        return Date.parse(started.trim() + " GMT") > mtimeMs + 1000;
    } catch {
        return false;
    }
}

export async function lockCatalog(folder: string): Promise<() => Promise<void>> {
    const dir = join(folder, 'claude-locks');
    await mkdir(dir, { recursive: true, mode: 0o700 });
    const owner = String(process.pid) + '.' + randomUUID();
    let ticket = '0.' + owner;
    await writeFile(join(dir, ticket), '', { flag: 'wx', mode: 0o600 });
    const release = () => rm(join(dir, ticket), { force: true });
    try {
        // Announce that we are choosing before reading the highest number. Choose the next
        // number, breaking ties by filename. Later arrivals cannot overtake an existing ticket.
        const number = 1 + Math.max(0, ...(await readdir(dir)).map(name => Number(name.split('.')[0]) || 0));
        const queued = String(number) + '.' + owner;
        await rename(join(dir, ticket), join(dir, queued));
        ticket = queued;
        for (let attempt = 0; attempt < 600; attempt++) {
            let wait = false;
            for (const other of await readdir(dir)) {
                const [position, pid] = other.split('.').map(Number);
                if (position === undefined || pid === undefined || !Number.isSafeInteger(pid) || pid <= 0) continue;
                if (position > number || (position === number && other >= ticket)) continue;
                const path = join(dir, other);
                if (await abandoned(path, pid)) await rm(path, { force: true });
                else wait = true;
            }
            if (!wait) return release;
            await delay(50);
        }
        throw new Error('Another Claude session is discovering this account’s models');
    } catch (error) {
        await release();
        throw error;
    }
}
