#
# Copyright 2026 KU Leuven.
# Licensed under the Apache License, Version 2.0, see LICENSE for details.
# SPDX-License-Identifier: Apache-2.0
#

"""Writes cases/halo_*.txt, the shell cases of a group with a halo (README.md), the only
shell cases not worked by hand.

    python3 halo.py

The row blur of snax-forge's blur_rows_v1: one SimdLanes axpbypcz unit of W uint8
lanes, (a + 2 b + c) >> 2 at uint16, its three taps from one stream through a halo link of
H = ceil(2 / W) beats. ROWS rows of COLS pixels, each padded to whole 64-bit words, are the
stream (random uint8 from numpy, seeded); each output element is the blur of the stream at
its place, zeros past its end (the flush), and every valid one (j < COLS - 2) is checked
against the kernel's X before a file is written. The cycles come from
snax/snax_group_rule.py, a cycle later: the shell's START is written in cycle 1.
"""

import sys
from pathlib import Path

import numpy as np

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[2] / "snax"))
from snax_group_rule import GroupRule  # noqa: E402

TAPS = 3


def blur(rng, rows, cols):
    """The stream (rows padded to whole words) and each element's blur, after the kernel's
    check."""
    padded = -(-cols // 8) * 8
    y = rng.integers(0, 255, size=(rows, padded), dtype=np.uint8, endpoint=True)
    s = np.concatenate([y.reshape(-1).astype(np.uint16), np.zeros(TAPS - 1, np.uint16)])
    out = ((s[:-2] + np.uint16(2) * s[1:-1] + s[2:]) // 4).astype(np.uint8)
    y16 = y.astype(np.uint16)
    x = ((y16[:, :-2] + np.uint16(2) * y16[:, 1:-1] + y16[:, 2:]) // 4).astype(np.uint8)
    assert (out.reshape(rows, padded)[:, : cols - 2] == x[:, : cols - 2]).all()
    return y.reshape(-1), out


def write(name, title, lanes, rows, cols, seed, d_in=1, ready=lambda c: 1, comment=()):
    stream, out = blur(np.random.default_rng(seed), rows, cols)
    n = len(stream) // lanes
    held = -(-(TAPS - 1) // lanes)
    m = GroupRule([dict(name="blur", L=0, ii=1, span=1, inputs=1)], [],
                  halos=[{"to": "blur", "input": 0, "held": held}])
    words = -(-n // d_in)

    def valid(c):  # a sliced reader has its words, then no more
        return (int(d_in == 1 or sum(t[0] for t in m.took) < words),)

    rows_, end = m.run(n, [1], valid, ready, n + held + 40, 1, (d_in,))
    assert end is not None, name
    busy = end
    lines = [f"# {title}", *(f"# {c}" for c in comment),
             f"# JOBS {n} (the source's beats), H = {held}: E - s = {busy}", "",
             "csrs START JOBS", "inputs 1", f"halo {TAPS} {lanes}"]
    lines += [f"din {d_in}"] if d_in > 1 else []
    lines += [f"words {n} 1", "data " + " ".join(map(str, stream)),
              "outs " + " ".join(map(str, out)), "cycles",
              "# src out  access  result  status"]
    # the shell's cycle s is the twin's s - 1: JOBS in 0, START in 1, busy from 2 to E + 1
    v0, r0 = valid(0)[0], ready(0)
    lines.append(f"{v0} {r0}  w 1 {n}  0  0    # 0: JOBS {n}")
    lines.append(f"{v0} {r0}  w 0 1  1  0    # 1: start accepted; busy from 2")
    for c in range(1, end + 1):
        v, r, _, _, _, cls, note = rows_[c]
        lines.append(f"{v[0]} {r}  -  -  1    # {c + 1}: {note}")
    lines.append(f"0 1  r 2  2  2    # {end + 2}: STATUS: done")
    lines.append(f"0 1  r 3  {busy}  2    # {end + 3}: BUSY_COUNTER: N + H"
                 + (" + the slicer's first take" if d_in > 1 else "")
                 + (" + the writer's stalls" if busy > n + held + (d_in > 1) else ""))
    (HERE / "cases" / f"{name}.txt").write_text("\n".join(lines) + "\n")


def main():
    write("halo_w8", "the row blur at W = 8 (H = 1): 3 rows of 13 pixels, each padded to 16, the "
          "writer not ready in cycles 4 and 8 to 9", 8, 3, 13, 8,
          ready=lambda c: 0 if c in (3, 7, 8) else 1,
          comment=["a fill load, then a load and a firing per beat, then a flush load; a "
                   "firing waits for the writer with its load, the source not popped"])
    write("halo_w1_slice", "the row blur at W = 1 (H = 2) through a slicer of 8 pops a word: "
          "2 rows of 6 pixels, each padded to 8", 1, 2, 6, 1, d_in=8,
          comment=["the slicer pops on the halo's pops (the fill's and the firings', none in "
                   "the flush) and takes the next word on its last pop"])


if __name__ == "__main__":
    main()
