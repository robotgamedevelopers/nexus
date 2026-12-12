"""The cap on a nexus_ssh job's output file (broker_tools.JOB_SCRIPT runs this on the machine, python3 -I -c, with the
job's output piped in): the out file grows linearly up to the cap less the tail's room, then keeps only a rolling tail
of the last `tail` bytes after a line "[nexus: N bytes elided]". The producer is never blocked or ended by the cap:
every byte is read from the pipe, kept or counted, whatever happens to the file (a full disk included).

Why (2026-12-12, amd-2): three jobs that tailed every job's out file matched their own and read their own output back,
and one out file grew to 162 GB and filled the disk. Nothing capped it.

The file is head | marker | region. Past the head, bytes are appended to the region; when the region holds twice the
tail, its last `tail` bytes are copied down behind a new marker and the file cut there (each byte is copied at most
once more: the cost is at most twice the writing). So the file is never more than the cap, and at the end it is the
head, the marker and exactly the last `tail` bytes. The record, <dir>/elided, says the bytes elided and in all, and
whether a write failed; once the command's exit (<dir>/exit.code, written by the job's shell) is there and the pipe has
nothing more for now, the record is written and the exit published as <dir>/exit (a daemon the command left holding
the pipe does not hold the exit back), and the pipe is drained to its end.

    python3 -I -c "$(cat job_out_cap.py)" <job dir> <cap bytes> <tail bytes>

Standard library only, and Python 3.6's syntax: it runs on every fleet machine's own python3.
"""

import errno
import os
import select
import sys

READ = 1 << 16          # the most one read takes from the pipe
MARK_MOST = 64          # room for the marker line, whatever N is
COPY = 1 << 20          # a compaction copies this much at a time
TAKE = 4096             # the most reads take_waiting makes
ASK = 256               # reads between asking whether the command has exited, while the pipe stays busy


def marker(elided):
    return ("\n[nexus: %d bytes elided]\n" % elided).encode()


def layout(cap, tail):
    """(head, tail) bytes for a cap: the head is what is left of the cap after the marker, twice the tail (the region
    before a compaction) and one read. A cap too small for the tail asked shrinks the tail first."""
    cap = max(int(cap), 0)
    tail = max(int(tail), 0)
    spare = cap - MARK_MOST - READ
    if spare < 3 * tail:
        tail = max(spare // 3, 0)
    return max(spare - 2 * tail, 0), tail


class Capper:
    def __init__(self, out, cap, tail, record=None):
        self.out = out                  # the out file, opened r+b (or w+b)
        self.head_room, self.tail = layout(cap, tail)
        self.record_path = record
        self.head = 0                   # bytes of the head written
        self.mark = 0                   # length of the marker written after the head (0 until the first elision)
        self.region = 0                 # bytes in the region after the marker
        self.elided = 0
        self.total = 0                  # every byte the producer wrote
        self.failed = ""                # the first write error, after which bytes are counted, not kept
        self.lost = 0                   # bytes not kept because a write failed

    def _write(self, at, data):
        if self.failed:
            self.lost += len(data)
            return False
        try:
            self.out.seek(at)
            self.out.write(data)
            return True
        except OSError as e:
            self.failed = errno.errorcode.get(e.errno, str(e.errno))
            self.lost += len(data)
            return False

    def feed(self, data):
        self.total += len(data)
        room = self.head_room - self.head
        if room > 0:
            part = data[:room]
            if self._write(self.head, part):
                self.head += len(part)
            data = data[room:]
        if not data:
            return
        if self._write(self.head + self.mark + self.region, data):
            self.region += len(data)
            if self.region >= 2 * self.tail:
                self.compact()

    def compact(self):
        """Keep the region's last `tail` bytes, behind a marker of everything elided so far."""
        drop = self.region - self.tail
        if drop <= 0 or self.failed:
            return
        try:
            self.out.flush()
            src = self.head + self.mark + drop
            mark = marker(self.elided + drop)
            dst = self.head + len(mark)
            # Forward, chunk by chunk: the destination is never past the source, so nothing is read after it is
            # written over.
            self.out.seek(self.head)
            self.out.write(mark)
            done = 0
            while done < self.tail:
                self.out.seek(src + done)
                chunk = self.out.read(min(COPY, self.tail - done))
                if not chunk:
                    break
                self.out.seek(dst + done)
                self.out.write(chunk)
                done += len(chunk)
            self.out.truncate(dst + done)
            self.out.flush()
            self.elided += drop
            self.mark = len(mark)
            self.region = done
        except OSError as e:
            self.failed = errno.errorcode.get(e.errno, str(e.errno))
        self.write_record()

    def finish(self):
        if self.region > self.tail:
            self.compact()
        try:
            self.out.flush()
        except OSError as e:
            self.failed = self.failed or errno.errorcode.get(e.errno, str(e.errno))
        self.write_record()

    def write_record(self):
        if self.record_path is None or (not self.elided and not self.failed):
            return
        text = "%d\n" % self.elided
        text += "total %d\n" % self.total
        if self.failed:
            text += "write-failed %s lost %d\n" % (self.failed, self.lost)
        tmp = self.record_path + ".tmp"
        try:
            with open(tmp, "w") as f:
                f.write(text)
            os.replace(tmp, self.record_path)
        except OSError:
            pass


def drain(read):
    """Read to the end, keeping nothing: the producer must never meet a closed pipe."""
    while True:
        try:
            if not read():
                return
        except InterruptedError:
            continue
        except OSError:
            return


def publish(directory):
    """The command's exit, written by its shell as exit.code, made visible as exit (once)."""
    code, final = os.path.join(directory, "exit.code"), os.path.join(directory, "exit")
    try:
        if os.path.exists(code) and not os.path.exists(final):
            os.replace(code, final)
            return True
    except OSError:
        pass
    return False


def run(fd, directory, cap, tail, poll=1.0, ready=None):
    """Read the pipe `fd` into <directory>/out under the cap to its end. `ready()` says whether the command has exited
    (its exit.code is there): asked when the pipe has been quiet for `poll` seconds (a test gives 0) and every ASK
    reads, so a chatty process the command left behind does not hold the exit back."""
    ready = ready or (lambda: os.path.exists(os.path.join(directory, "exit.code")))
    published, ended, reads = False, False, 0
    capper = None
    try:
        out = open(os.path.join(directory, "out"), "r+b")
        capper = Capper(out, cap, tail, os.path.join(directory, "elided"))
        while not ended:
            if not published:
                readable, _, _ = select.select([fd], [], [], poll)
                if (not readable or reads % ASK == ASK - 1) and ready():
                    # The command is done, so all it wrote is in the pipe: read what is there now, then publish
                    # the exit. Something it left running may write more; that is still read, to the pipe's end.
                    ended = take_waiting(fd, capper)
                    capper.finish()
                    publish(directory)
                    published = True
                    continue
                if not readable:
                    continue
            try:
                data = os.read(fd, READ)
            except InterruptedError:
                continue
            reads += 1
            if not data:
                break
            capper.feed(data)
        capper.finish()
        out.close()
    except Exception:
        # Whatever went wrong with the file, the producer still gets its pipe drained.
        drain(lambda: os.read(fd, READ))
    if not published:
        publish(directory)
    return capper


def take_waiting(fd, capper):
    """Feed what the pipe holds now, without waiting for more (at most TAKE reads, so a writer faster than this never
    keeps it here): True when it reached the pipe's end."""
    os.set_blocking(fd, False)
    try:
        for _ in range(TAKE):
            try:
                data = os.read(fd, READ)
            except (BlockingIOError, InterruptedError):
                return False
            if not data:
                return True
            capper.feed(data)
        return False
    finally:
        os.set_blocking(fd, True)


def main(argv):
    directory, cap, tail = argv[0], int(argv[1]), int(argv[2])
    run(0, directory, cap, tail)


if __name__ == "__main__":
    main(sys.argv[1:])
