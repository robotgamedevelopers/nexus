// The driver checks the selected project sources on every SDK start, including a resume.
// Ownership is an OS identity check. It cannot establish who authored a same-user file.
import { lstatSync, type Stats } from 'node:fs';
import { join } from 'node:path';
import type { SettingSource } from '@anthropic-ai/claude-agent-sdk';

type Metadata = Pick<Stats, 'uid' | 'mode' | 'nlink' | 'isDirectory' | 'isFile'>;

/** Return whether the wall must also protect the directory containing the selected settings. */
export function checkProjectSettings(cwd: string, sources: readonly SettingSource[],
    uid = process.getuid?.(), inspect: (path: string) => Metadata | undefined = path => lstatSync(path, { throwIfNoEntry: false })): boolean {
    const project = sources.includes('project');
    const local = sources.includes('local');
    if (!project && !local) return false;

    function check(path: string, directory: boolean): boolean {
        const st = inspect(path);
        if (st === undefined) return false;
        // lstat leaves a symbolic link as a link. Never look inside a linked .claude directory.
        if (directory ? !st.isDirectory() : !st.isFile() || st.nlink !== 1) {
            throw new Error(`Claude settings: ${path} must be ${directory ? 'a directory' : 'a regular file with one name'} without links`);
        }
        if (uid === undefined || st.uid !== uid || (st.mode & 0o022) !== 0) {
            throw new Error(`Claude settings: ${path} must belong to the driver user and allow no group or other writes`);
        }
        return true;
    }

    if (!check(cwd, true)) throw new Error(`Claude settings: missing working directory ${cwd}`);
    const dir = join(cwd, '.claude');
    if (check(dir, true)) {
        if (project) check(join(dir, 'settings.json'), false);
        if (local) check(join(dir, 'settings.local.json'), false);
    }
    check(join(cwd, '.mcp.json'), false);
    return true;
}
