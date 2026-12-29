"""Each cut runs on a fresh synthetic store. Restore only after a witnessed kill."""
import os
from pathlib import Path
import re
import signal
import subprocess
import sys
import tempfile


def test(seed):
    with tempfile.TemporaryDirectory(prefix="limit-day-") as temp:
        state = Path(temp, 'state')
        state.mkdir()
        env = dict(os.environ, HOME=temp, TMPDIR=temp, XDG_CONFIG_HOME=str(state/'config'))

        def phase(which):
            result = subprocess.run([sys.argv[1], sys.argv[2], state, str(seed), which], cwd=temp,
                                    env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
            lines = result.stdout.splitlines()
            for line in lines:
                if line.startswith(('REPORT ', 'TIMING ', 'RESUMED ', 'END ', 'FAIL ', 'EXCEPTION')) or (
                        seed in (128, 129, 130, 200) and line.startswith('MOVE ')):
                    print(line, flush=True)
            if result.returncode not in (0, -signal.SIGKILL):
                print('\n'.join(line for line in lines if line.startswith(('STATE ', 'SEND ', 'MOVE ')))[-1800:])
            return result.returncode, result.stdout

        code, log = phase("limit")
        if seed > 200:
            assert code == -signal.SIGKILL and (state/'seq').is_file() and f"MOVE {seed - 200} " in log
            assert 'FAIL ' not in log
            code, log = phase("limit-after")
        assert code == 0
        return int(re.search(r'END \d+ errors=0 steps=(\d+)', log)[1])


if __name__ == '__main__':
    scenario = int(sys.argv[3])
    steps = test(scenario)
    if scenario == 200:
        assert steps > 3
        failed = []
        for i in range(1, steps+1):
            try:
                test(200 + i)
            except AssertionError:
                failed.append(i)
        print('Crash steps', steps, 'failed', failed)
        assert not failed
