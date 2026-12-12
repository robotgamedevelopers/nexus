"""The cap on a nexus_ssh job's out file (nexus_rpc/job_out_cap.py, run by broker_tools.JOB_SCRIPT on the machine):
past the cap the file keeps its head, "[nexus: N bytes elided]" and the last `tail` bytes, the producer's pipe is
always drained, and the job's elided file and the reply say how many bytes went (2026-12-12: a job that read its own out
file back grew it to 162 GB on amd-2). No clock: the producers are fakes fed in a loop or through a pipe, and nothing
waits on time but a bounded wait for a thread this test started."""

import errno
import io
import os
import random
import shutil
import subprocess
import tempfile
import threading
import unittest
from pathlib import Path

from nexus_rpc import broker_tools, job_out_cap

MIB = 1 << 20


class Pattern:
    """A stream that is a function of its offset, never held whole: chunk i is i's eight bytes, then filler."""

    def __init__(self, size=MIB):
        self.size = size
        self.buf = bytearray(b"x" * size)

    def chunk(self, i):
        self.buf[:8] = i.to_bytes(8, "big")
        self.buf[-1:] = b"\n"
        return bytes(self.buf)


def model(stream, cap, tail):
    """What the out file must hold for a whole stream, by the layout's arithmetic."""
    head, tail = job_out_cap.layout(cap, tail)
    if len(stream) <= head + tail:
        return stream
    elided = len(stream) - head - tail
    return stream[:head] + job_out_cap.marker(elided) + stream[len(stream) - tail:]


class Cap(unittest.TestCase):
    def setUp(self):
        self.dir = Path(tempfile.mkdtemp(prefix="nexus-jobcap-")).resolve()
        self.addCleanup(shutil.rmtree, self.dir)
        (self.dir / "out").write_bytes(b"")

    def capper(self, cap, tail):
        out = open(self.dir / "out", "r+b")
        self.addCleanup(out.close)
        return job_out_cap.Capper(out, cap, tail, str(self.dir / "elided"))

    def test_three_gib_ends_within_the_cap_with_its_head_the_marker_and_its_last_64_mib(self):
        cap, tail = 1 << 30, 64 * MIB
        capper, pattern = self.capper(cap, tail), Pattern()
        chunks = 3 * 1024                      # 3 GiB in 1 MiB chunks, made one at a time
        for i in range(chunks):
            capper.feed(pattern.chunk(i))
            self.assertLessEqual(os.path.getsize(self.dir / "out"), cap)
        capper.finish()
        size = os.path.getsize(self.dir / "out")
        self.assertLessEqual(size, cap)
        head = capper.head_room
        elided = chunks * MIB - head - tail
        mark = job_out_cap.marker(elided)
        self.assertEqual(size, head + len(mark) + tail)
        self.assertEqual(capper.elided, elided)
        self.assertEqual(capper.total, chunks * MIB)
        with open(self.dir / "out", "rb") as f:
            # The head is the stream's start, linearly.
            for i in (0, 1, head // MIB - 1):
                f.seek(i * MIB)
                self.assertEqual(f.read(MIB), pattern.chunk(i))
            f.seek(head)
            self.assertEqual(f.read(len(mark)), mark)
            self.assertIn(b"[nexus: %d bytes elided]" % elided, mark)
            # The last 64 MiB intact: every chunk of it, in order.
            for k in range(tail // MIB):
                self.assertEqual(f.read(MIB), pattern.chunk(chunks - tail // MIB + k), k)
            self.assertEqual(f.read(), b"")
        self.assertEqual((self.dir / "elided").read_text(), f"{elided}\ntotal {chunks * MIB}\n")

    def test_a_small_job_is_unchanged_and_has_no_record(self):
        capper = self.capper(1 << 30, 64 * MIB)
        for line in (b"hello\n", b"", b"world\n" * 1000):
            capper.feed(line)
        capper.finish()
        self.assertEqual((self.dir / "out").read_bytes(), b"hello\n" + b"world\n" * 1000)
        self.assertFalse((self.dir / "elided").exists())

    def test_any_stream_in_any_pieces_is_the_layout(self):
        rng = random.Random(7)
        for case in range(60):
            cap = rng.randint(job_out_cap.MARK_MOST + job_out_cap.READ, 400000)
            tail = rng.choice([0, 1, 100, 5000, 70000, 10 ** 6])
            length = rng.choice([0, 10, cap // 2, cap, 3 * cap, rng.randint(0, 5 * cap)])
            stream = bytes(rng.getrandbits(8) for _ in range(min(length, 64))) * (length // 64 + 1)
            stream = stream[:length]
            (self.dir / "out").write_bytes(b"")
            capper = self.capper(cap, tail)
            at = 0
            while at < len(stream):
                n = rng.randint(1, job_out_cap.READ)
                capper.feed(stream[at:at + n])
                at += n
            capper.finish()
            got = (self.dir / "out").read_bytes()
            self.assertLessEqual(len(got), cap, case)
            self.assertEqual(got, model(stream, cap, tail), case)

    def test_a_cap_smaller_than_the_tail_shrinks_the_tail(self):
        head, tail = job_out_cap.layout(job_out_cap.MARK_MOST + job_out_cap.READ + 3000, 64 * MIB)
        self.assertEqual((head, tail), (1000, 1000))
        self.assertEqual(job_out_cap.layout(0, 64 * MIB), (0, 0))

    def test_a_failed_write_drops_bytes_but_never_the_producer(self):
        class Full(io.BytesIO):
            def write(self, data):
                if self.tell() + len(data) > 1000:
                    raise OSError(errno.ENOSPC, "No space left on device")
                return super().write(data)

        capper = job_out_cap.Capper(Full(), 1 << 30, 64 * MIB, str(self.dir / "elided"))
        for _ in range(100):
            capper.feed(b"y" * 100)
        capper.finish()
        self.assertEqual(capper.total, 10000)
        self.assertEqual(capper.failed, "ENOSPC")
        self.assertEqual(capper.lost, 9000)
        self.assertEqual((self.dir / "elided").read_text(), "0\ntotal 10000\nwrite-failed ENOSPC lost 9000\n")


class Pipe(unittest.TestCase):
    """job_out_cap.run on a real pipe, the producer a thread of this test."""

    def setUp(self):
        self.dir = Path(tempfile.mkdtemp(prefix="nexus-jobcap-")).resolve()
        self.addCleanup(shutil.rmtree, self.dir)
        (self.dir / "out").write_bytes(b"")

    def test_the_whole_stream_is_read_and_the_exit_published_at_its_end(self):
        r, w = os.pipe()
        cap, tail, pattern, chunks = 4 * MIB, MIB // 2, Pattern(64 * 1024), 400     # 25 MiB through a 4 MiB cap
        wrote = []

        def produce():
            with os.fdopen(w, "wb") as f:
                for i in range(chunks):
                    f.write(pattern.chunk(i))
                    wrote.append(i)
            (self.dir / "exit.code").write_text("0\n")

        thread = threading.Thread(target=produce)
        thread.start()
        capper = job_out_cap.run(r, str(self.dir), cap, tail, ready=lambda: False)
        thread.join(30)
        os.close(r)
        self.assertEqual(len(wrote), chunks)            # the producer was never stopped
        self.assertEqual(capper.total, chunks * 64 * 1024)
        self.assertLessEqual(os.path.getsize(self.dir / "out"), cap)
        self.assertTrue(capper.elided)
        self.assertEqual((self.dir / "exit").read_text(), "0\n")
        self.assertFalse((self.dir / "exit.code").exists())
        with open(self.dir / "out", "rb") as f:
            f.seek(-64 * 1024, os.SEEK_END)
            self.assertEqual(f.read(), pattern.chunk(chunks - 1))

    def test_something_left_holding_the_pipe_does_not_hold_the_exit_back(self):
        r, w = os.pipe()
        os.write(w, b"the command's own output\n")
        (self.dir / "exit.code").write_text("3\n")
        published = threading.Event()
        real = job_out_cap.publish

        def publish(directory):
            done = real(directory)
            published.set()
            return done

        job_out_cap.publish = publish
        self.addCleanup(setattr, job_out_cap, "publish", real)
        thread = threading.Thread(target=job_out_cap.run, args=(r, str(self.dir), 1 << 30, 64 * MIB),
                                  kwargs={"poll": 0})
        thread.start()
        self.assertTrue(published.wait(30))
        self.assertEqual((self.dir / "exit").read_text(), "3\n")
        self.assertEqual((self.dir / "out").read_bytes(), b"the command's own output\n")
        os.write(w, b"a daemon's line\n")
        os.close(w)
        thread.join(30)
        self.assertFalse(thread.is_alive())
        os.close(r)
        self.assertEqual((self.dir / "out").read_bytes(), b"the command's own output\na daemon's line\n")


class Script(unittest.TestCase):
    """The real JOB_SCRIPT under /bin/sh in a home of its own, as test_git_grant's SshJobs does: a run that waits for
    its job's exit. Each command ends by itself."""

    def run_job(self, job, command, cap=None, tail=None):
        home = Path(tempfile.mkdtemp(prefix="nexus-jobcap-home-")).resolve()
        self.addCleanup(shutil.rmtree, home)
        env = {"HOME": str(home), "SHELL": "/bin/sh", "PATH": "/usr/bin:/bin:/usr/sbin:/sbin", "LANG": "C"}
        line = broker_tools.job_command("run", job, 60, command, cap=cap, tail=tail)
        done = subprocess.run(["/bin/sh", "-c", line], env=env, cwd=home, stdin=subprocess.DEVNULL,
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=120)
        return home / ".nexus-jobs" / job, done.stdout

    def test_a_small_job_is_as_it_was(self):
        d, said = self.run_job("00000000000000a1", "echo hi; echo err >&2; exit 4")
        self.assertIn(b"nexus-job-exit 00000000000000a1 4 ", said)
        self.assertEqual((d / "out").read_bytes(), b"hi\nerr\n")
        self.assertEqual((d / "exit").read_text(), "4\n")
        self.assertFalse((d / "elided").exists())
        result, word = broker_tools.job_reply("bench", "00000000000000a1", 60, 0, said)
        self.assertEqual(word, "exit 4")
        self.assertEqual(result["content"][0]["text"], "Exit 4\nhi\nerr\n")

    def test_the_job_knows_its_own_directory(self):
        d, said = self.run_job("00000000000000a2", 'printf "%s" "$NEXUS_JOB_DIR"')
        self.assertEqual((d / "out").read_text(), str(d))

    def test_a_job_past_the_cap_is_capped_and_says_so(self):
        cap, tail = 600000, 100000
        command = "i=0; while [ $i -lt 4000 ]; do printf '%0999d\\n' $i; i=$((i + 1)); done; echo END"
        d, said = self.run_job("00000000000000a3", command, cap=cap, tail=tail)
        out = (d / "out").read_bytes()
        stream = b"".join(b"%0999d\n" % i for i in range(4000)) + b"END\n"
        self.assertLessEqual(len(out), cap)
        self.assertEqual(out, model(stream, cap, tail))
        elided = int((d / "elided").read_text().split()[0])
        self.assertEqual(elided, len(stream) - job_out_cap.layout(cap, tail)[0] - job_out_cap.layout(cap, tail)[1])
        result, word = broker_tools.job_reply("bench", "00000000000000a3", 60, 0, said)
        self.assertEqual(word, f"exit 0 elided {elided}")
        text = result["content"][0]["text"]
        self.assertIn(f"{elided} bytes from its middle were elided", text)
        self.assertTrue(text.endswith("END\n"))


if __name__ == "__main__":
    unittest.main()
