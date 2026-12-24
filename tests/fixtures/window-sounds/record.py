"""Records every sound v1.0.80 ships, as v1.0.80's own code renders it. Nothing is played.

    python3 record.py <repository> <output directory>

It takes three of v1.0.80's files from the repository by their content (their git blob ids, below), compiles v1's own
synthesis (src/ui_audio_cue.cpp) into a program that renders each cue at 48 kHz, and writes:

    cues.tsv      a line a cue, in name order: its name, its count of samples, then a tab-separated field a part:
                  from_hz to_hz duration_ms gain synth notes attack_ms decay_ms sweep_ms gap_ms noise
    samples.f32   the cues' samples in that order, mono, little-endian 32-bit floats

The cues are the entries of `sounds` in v1.0.80's policy/rules/config.json, read as v1's src/window_app.cpp reads them
(an entry that is a name is that entry), and `copy`, which that file leaves to the window's default
(src/window_app.h, copyChirp). Never edit the output by hand: record it again.
"""
import json
import pathlib
import subprocess
import sys
import tempfile

BLOBS = {  # v1.0.80
    "ui_audio_cue.cpp": "a193b3cfd6ebdcb17290ae5dffbf34f4efc7d5f6",
    "ui_audio_cue.h": "f53c670b3fea8e98078f118605e0b454cbd169a4",
    "config.json": "0cb8ddacda3b73a04eb1b786e9fff61f0d88e3e5",
}
COPY = {"from_hz": 1600, "to_hz": 480, "duration_ms": 32, "gain": 0.04}

MAIN = r"""
#include "ui_audio_cue.h"
#include <cstdio>
#include <iostream>
int main() {
    int parts;
    while (std::cin >> parts) {
        nexus::Chirp cue;
        for (int i = 0; i < parts; ++i) {
            nexus::Chirp p;
            std::cin >> p.startHz >> p.endHz >> p.durationMs >> p.gain >> p.synth >> p.notes >> p.attackMs >> p.decayMs >>
                p.sweepMs >> p.gapMs >> p.noise;
            if (i == 0) cue = p; else cue.then.push_back(p);
        }
        const auto samples = nexus::renderCue(cue, 48000);
        std::fprintf(stderr, "%zu\n", samples.size());
        std::fwrite(samples.data(), sizeof(float), samples.size(), stdout);
    }
}
"""


def part(p):
    return " ".join(str(v) for v in (
        p.get("from_hz", 440), p.get("to_hz", 440), p.get("duration_ms", 50), p.get("gain", 0), int(p.get("synth", False)),
        p.get("notes", 1), p.get("attack_ms", 0), p.get("decay_ms", 0), p.get("sweep_ms", 0), p.get("gap_ms", 0),
        int(p.get("noise", False))))


def main(repository, out):
    out = pathlib.Path(out)
    with tempfile.TemporaryDirectory() as tmp:
        tmp = pathlib.Path(tmp)
        for name, blob in BLOBS.items():
            (tmp / name).write_bytes(subprocess.check_output(["git", "-C", repository, "cat-file", "blob", blob]))
        (tmp / "main.cpp").write_text(MAIN)
        subprocess.check_call(["c++", "-std=c++20", "-O2", "-I", str(tmp), str(tmp / "main.cpp"),
                               str(tmp / "ui_audio_cue.cpp"), "-o", str(tmp / "render")])
        sounds = dict(json.loads((tmp / "config.json").read_text())["sounds"], copy=COPY)
        rows = []
        for name in sorted(sounds):
            cue = sounds[name]
            if isinstance(cue, str):
                cue = sounds[cue]
            rows.append((name, [part(p) for p in cue.get("parts", [cue])]))
        text = "".join(f"{len(parts)} {' '.join(parts)}\n" for _, parts in rows)
        done = subprocess.run([str(tmp / "render")], input=text.encode(), capture_output=True, check=True)
    counts = done.stderr.decode().split()
    assert len(counts) == len(rows)
    (out / "samples.f32").write_bytes(done.stdout)
    (out / "cues.tsv").write_text("".join("\t".join([name, n, *parts]) + "\n" for (name, parts), n in zip(rows, counts)))


main(sys.argv[1], sys.argv[2])
