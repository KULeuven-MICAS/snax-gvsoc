#
# Copyright 2026 KU Leuven.
# Licensed under the Apache License, Version 2.0, see LICENSE for details.
# SPDX-License-Identifier: Apache-2.0
#

"""Writes cases/*.txt, the shared group cases (README.md), from the control rule.

    python3 gen.py

The group rule of snax/snax_group_rule.py (written from snax-forge's control rule,
Control, not from snax/snax_group.hpp) steps each case, whose cycle table is
written with a comment per cycle; every dot variant's busy cycles E - s are
checked against the rule's formulas before a file is written, so a case never
states a total the formula does not give. The files are checked in; tb.cpp reads them.
The W = 1 cases carry their data: seeded random int64 beats and each job's sum from numpy
(so this script needs numpy).
"""

import sys
from pathlib import Path

import numpy as np

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[2] / "snax"))
from snax_group_rule import GroupRule  # noqa: E402

W = 4

# dot 2-6: (datapath, L, span, inputs) per unit, the link's depth, whose T is N / W
VARIANTS = {
    2: ([("mul", "SimdLanes", 0, 1, 2), ("sum", "TreeAccumulate", 1, 1, 0)], 1, "sum"),
    3: ([("mul", "SimdLanes", 0, 1, 2), ("sum", "TreeAccumulate", 1, 1, 0)], 0, "sum"),
    4: ([("mac", "Mac", 1, 1, 2), ("sum", "TreeAccumulate", 1, 1, 0)], 0, "mac"),
    5: ([("mac", "Mac", 1, 1, 2), ("sum", "SerialAccumulate", 1, W, 0)], 0, "mac"),
    6: ([("mac", "Mac", 1, 1, 2), ("sum", "SerialAccumulate", 1, W, 0)], 1, "mac"),
}


def formula(v, t, j, w=W):
    """The busy cycles E - s of dot variant v at w lanes."""
    return {2: j * t + 2, 3: j * t + 1, 4: j * t + 2, 5: j * (t + w - 1) + 2,
            6: (j - 1) * max(t, w) + t + w + 2}[v]


def dot_data(seed, jobs, beats, lanes):
    """Random int64 beats of a and b (lane l of beat i is element i * lanes + l) and each job's
    sum of products over its beats, wrapping at int64 as the datapaths do."""
    rng = np.random.default_rng(seed)
    i64 = np.iinfo(np.int64)
    a, b = (rng.integers(i64.min, i64.max, size=jobs * beats * lanes, dtype=np.int64,
                         endpoint=True) for _ in range(2))
    sums = (a * b).reshape(jobs, beats * lanes).sum(axis=1, dtype=np.int64)
    return {"lanes": lanes, "a": a.tolist(), "b": b.tolist(), "sums": sums.tolist()}


def held_data(seed, jobs, beats, lanes, h):
    """Random int64 beats of a (lane l of beat i is element i * lanes + l), b one value every h
    beats (a held input's, one lane for all), and each job's sum of a * its b over its beats,
    wrapping at int64 as the datapaths do."""
    rng = np.random.default_rng(seed)
    i64 = np.iinfo(np.int64)
    a = rng.integers(i64.min, i64.max, size=jobs * beats * lanes, dtype=np.int64, endpoint=True)
    b = rng.integers(i64.min, i64.max, size=jobs * beats // h, dtype=np.int64, endpoint=True)
    prods = a.reshape(-1, h * lanes) * b[:, None]
    sums = prods.reshape(jobs, beats * lanes).sum(axis=1, dtype=np.int64)
    return {"lanes": lanes, "a": a.tolist(), "b": b.tolist(), "sums": sums.tolist()}


def packed_words(sent_at, pushes_at, d_out):
    """The words the packer sends: push n's result is -(n + 1), its low 64 / d_out bits at its
    slice, the slices above a short last word zero (snax_group.hpp's SnaxPacker)."""
    bits, words, word, slice_, n = 64 // d_out, [], 0, 0, 0
    for push, sent in zip(pushes_at, sent_at):
        if not push:
            continue
        word = 0 if slice_ == 0 else word
        word |= ((-(n + 1)) & ((1 << bits) - 1)) << (slice_ * bits)
        n += 1
        if sent:
            words.append(word)
            slice_ = 0
        else:
            slice_ += 1
    return words


def write(name, title, units, depths, jobs, ts, valid=lambda c: (1, 1), ready=lambda c: 1,
          formula_total=None, comment=(), data=None, d_out=1, d_in=(), links=None, forks=(),
          fork_links=(), halos=(), header=()):
    # A chain: link k joins unit k to unit k + 1's only input; or ``links`` as (from, to,
    # depth) with ``forks`` for a group of several chains, each link into its consumer's next
    # input in line order (a join's, as tb.cpp numbers them)
    if links is None:
        links = [{"from": units[k][0], "to": units[k + 1][0], "to_input": 0, "depth": d}
                 for k, d in enumerate(depths)]
    else:
        fed = {}
        links = [{"from": x[0], "to": x[1], "to_input": fed.setdefault(x[1], []).append(x)
                  or len(fed[x[1]]) - 1, "depth": x[2],
                  **({"hold": True} if len(x) > 3 and x[3] else {})} for x in links]
        depths = [e["depth"] for e in links]
    # a fork's buffered branch (fork, consumer, depth): its occupancy after the links'
    fork_links = [{"fork": f, "to": b, "to_input": 0, "depth": d} for f, b, d in fork_links]
    depths = list(depths) + [e["depth"] for e in fork_links]
    m = GroupRule([dict(name=u[0], datapath=u[1], L=u[2], ii=1, span=u[3], inputs=u[4],
                        seed=len(u) > 5 and u[5], **(u[6] if len(u) > 6 else {}))
                   for u in units], links, forks=forks, fork_links=fork_links,
                  halos=halos)  # fmt: skip
    several = len(m.outputs) > 1
    sliced = [(i, d) for i, d in enumerate(d_in) if d > 1]
    if sliced:  # a sliced input's reader has ceil(pops / d_in) words, then no more
        fired = m.firings_per_run(jobs, ts)
        port = [(k, len(u) > 5 and u[5] and j == u[4] - 1)
                for k, u in enumerate(units) for j in range(u[4])]  # a halo's source: N pops
        pops = [fired[port[i][0]] // (ts[port[i][0]] if port[i][1] else 1) for i, _ in sliced]
        words = [-(-n // d) for n, (_, d) in zip(pops, sliced)]
        given = valid

        def valid(c):
            v = list(given(c))
            for at, (i, _) in enumerate(sliced):
                if sum(t[at] for t in m.took) >= words[at]:
                    v[i] = 0
            return tuple(v)
    rows, end = m.run(jobs, ts, valid, ready, 64, d_out, d_in)
    if end is None:
        empty = 0 in (jobs if several else [jobs]) or 0 in ts
        assert empty, name
        last = 3
    else:
        last = end + 2
    rows = rows[: last + 1]
    classes = {k: sum(1 for r in rows if r[5] == k) for k in ("busy", "stall_in", "stall_out", "flush")}
    total = sum(classes.values())
    if formula_total is not None and total != formula_total:
        raise SystemExit(f"{name}: the rule gives E - s = {total}, the formula {formula_total}")
    lines = [f"# {title}", *(f"# {c}" for c in comment), ""]
    for u in units:
        k = units.index(u)
        extra = u[6] if len(u) > 6 else {}
        lines.append(f"unit {u[0]} {u[1]} latency {u[2]} ii 1 span {u[3]} t {ts[k]} "
                     f"inputs {u[4]}" + (" seed 1" if len(u) > 5 and u[5] else "")
                     + (f" rows {extra['rows']}" if extra.get("rows", 1) > 1 else "")
                     + (f" hold_beats {extra['hold_beats']}" if "hold_beats" in extra else "")
                     + "".join(f" hold {j}" for j in extra.get("hold", ())))  # fmt: skip
    for e in links:
        lines.append(f"link {e['from']} {e['to']} depth {e['depth']}"
                     + (" hold" if e.get("hold") else ""))
    for f in forks:
        lines.append("fork " + " ".join(f"{u}.{j}" for u, j in f))
    for e in fork_links:
        lines.append(f"forkbuf {e['fork']} {e['to']} depth {e['depth']}")
    for h in halos:
        src = "link" if h["input"] == "link" else f"input {h['input']}"
        lines.append(f"halo {h['to']} {src} held {h['held']}")
    if several:
        lines.append("outputs " + " ".join(units[k][0] for k in m.outputs))
    lines.append("jobs " + (" ".join(map(str, jobs)) if several else str(jobs)))
    if d_out > 1:
        lines.append(f"dout {d_out}")
    lines += [f"din {i} {d}" for i, d in sliced]
    lines += list(header)
    result = "ignored" if (0 in (jobs if several else [jobs]) or 0 in ts) else "taken"
    lines.append(f"start 0 {result}")
    if end is not None:
        heads = sum(r[2][0][0] for r in rows)
        lines.append(f"expect run index=0 firings={heads} busy={classes['busy']} "
                     f"stall_in={classes['stall_in']} stall_out={classes['stall_out']} "
                     f"flush={classes['flush']}")
        lines.append(f"# E - s = {total}" + (f", the rule's formula" if formula_total else ""))
    if d_out > 1:
        pushes_at = [r[2][m.output][1] for r in rows]
        words = packed_words([x[0] for x in m.sent[: len(rows)]], pushes_at, d_out)
        lines.append("words " + " ".join(f"0x{w:016x}" for w in words))
    if data is not None:
        lines.append(f"lanes {data['lanes']}")
        lines += [f"data {x} " + " ".join(map(str, data[x])) for x in ("a", "b")]
        lines.append("sums " + " ".join(map(str, data["sums"])))
    if forks:  # each place in valid(c) once, named unit.port
        ports = ["a", "b"]
        names = [None] * m.n_valid
        for u, places in zip(units, m.place):
            for j, i in enumerate(places):
                seed = len(u) > 5 and u[5] and j == u[4] - 1
                names[i] = names[i] or f"{u[0]}.{'seed' if seed else ports[j]}"
    else:
        names = [x for u in units for x in ((["a", "b"][:u[4]] if not (len(u) > 5 and u[5])
                 else [*["a", "b"][:u[4] - 1], f"{u[0]}.seed"]) if u[4] else [])]
    readies = " ".join(f"{units[k][0]}.ready" for k in m.outputs) if several else "ready"
    lines += ["", f"# {' '.join(names)} {readies} | "
              + " | ".join(f"{u[0]} fire give" for u in units)
              + (" | " + " ".join(f"occ{k}" for k, d in enumerate(depths) if d) if any(depths) else "")
              + (" | " + " ".join(f"load{x}" for x in range(len(halos))) if halos else "")
              + (" | " + " ".join(f"took{i}" for i, _ in sliced) if sliced else "")
              + (" | sent" if d_out > 1 else "") + " | busy", "cycles"]
    for c, (v, r, out, occ, busy, cls, note) in enumerate(rows):
        rs = " ".join(map(str, r)) if several else str(r)
        cols = " ".join(map(str, v)) + f" {rs} | " + " | ".join(f"{f} {g}" for f, g in out)
        if any(depths):
            cols += " | " + " ".join(str(occ[k]) for k, d in enumerate(depths) if d)
        if halos:
            cols += " | " + " ".join(map(str, m.loads[c]))
        if sliced:
            cols += " | " + " ".join(map(str, m.took[c]))
        if d_out > 1:
            cols += f" | {m.sent[c][0]}"
            note += " (word sent)" if m.sent[c][0] else ""
        lines.append(f"{cols} | {busy}    # {c}: {note}")
    (HERE / "cases" / f"{name}.txt").write_text("\n".join(lines) + "\n")
    return total


def hold_beats_cases():
    """A unit without a bank that holds (hold_beats H): the softmax's exp of a row's scores
    against its max, then the row sum. exp (SimdLanes, a's lanes, b one value a row held for
    its H = 4 firings, taken where fired mod H = 0) -> a wire -> sum (TreeAccumulate, T = H, a
    row's beats in order), JOBS 3 rows: at L 0 and at 4 stages, alone and with the writer not
    ready, and at L 0 with b missing between its takes."""
    h, jobs = 4, 3
    for stages, seed in ((0, 11), (4, 13)):
        exp = ("exp", "SimdLanes", stages, 1, 2, False, {"hold_beats": h, "hold": [1]})
        units = [exp, ("sum", "TreeAccumulate", 1, 1, 0)]
        at = f"L {stages}" + (f" (stages {stages})" if stages else "")
        tag = f"hold_beats_h{h}" + (f"_l{stages}" if stages else "")
        write(tag, f"exp (SimdLanes at {at}, b held for H = {h} firings) -> a wire -> sum "
              f"(TreeAccumulate, T {h}), JOBS {jobs}", units, [0], jobs, [1, h],
              comment=["b is taken on the exp's firings 0, 4 and 8 and kept for the row's other "
                       "three; a row's beats reach the sum one after another",
                       f"random int64 data (numpy seed {seed}); each job's sum of a * its b"],
              data=held_data(seed, jobs, h, W, h))
        write(f"{tag}_backpressure", f"the same at {at}, the writer not ready in cycles 4 to 6",
              units, [0], jobs, [1, h], ready=lambda c: 0 if 4 <= c <= 6 else 1,
              comment=["the sum holds its first row's result, the exp its next beat on the "
                       "wire; b is still taken once a row",
                       f"random int64 data (numpy seed {seed + 1}); each job's sum of a * its b"],
              data=held_data(seed + 1, jobs, h, W, h))
    exp = ("exp", "SimdLanes", 0, 1, 2, False, {"hold_beats": h, "hold": [1]})
    late = {2, 3, 4, 5}  # b missing on firings 1 to 3 (no wait) and on firing 4's cycle (a wait)
    write(f"hold_beats_h{h}_b_late", f"exp (SimdLanes, b held for H = {h}) -> a wire -> sum "
          f"(TreeAccumulate, T {h}), JOBS {jobs}, b missing in cycles 2 to 5",
          [exp, ("sum", "TreeAccumulate", 1, 1, 0)], [0], jobs, [1, h],
          valid=lambda c: (1, 0 if c in late else 1),
          comment=["b is needed only where fired mod H = 0: its absence on the row's other "
                   "firings costs nothing, on the next row's first a stall_in cycle",
                   "random int64 data (numpy seed 15); each job's sum of a * its b"],
          data=held_data(15, jobs, h, W, h))


def seed_cases():
    """The fold's seed: a seeded unit's last outer input is its seed,
    one beat per job; its job's first beat waits for it (fire = a.valid and (not first or
    seed.valid)), the firing takes it. Two folds in a chain, acc (TreeAccumulate, T 2) into sum
    (TreeAccumulate, T 2) by a wire, JOBS 2, unseeded, the first seeded, both seeded: with
    every seed there from the start the three take the same cycles. A late seed on matvec_acc_v1's
    sum (TreeAccumulate, T 4, JOBS 2) and on a SerialAccumulate (span 4) after a Mac."""
    def chain(seed_acc, seed_sum):
        return [("acc", "TreeAccumulate", 1, 1, 1 + seed_acc, seed_acc),
                ("sum", "TreeAccumulate", 1, 1, seed_sum, seed_sum)]
    ones = {(0, 0): (1,), (1, 0): (1, 1), (1, 1): (1, 1, 1)}
    totals = {}
    for (sa, ss), name, what in (((0, 0), "seed_none", "neither seeded"),
                                 ((1, 0), "seed_first", "acc seeded, sum not"),
                                 ((1, 1), "seed_both", "both seeded")):
        totals[name] = write(name, f"acc (TreeAccumulate, T 2) -> a wire -> sum (TreeAccumulate, "
                             f"T 2), JOBS 2: {what}, every seed there", chain(sa, ss), [0], 2,
                             [2, 2], valid=lambda c, v=ones[(sa, ss)]: v,
                             comment=["a seeded unit takes its seed with its job's first "
                                      "firing; the cycles as unseeded"])
    assert len(set(totals.values())) == 1, totals
    late = {1, 2, 3, 8, 9}
    write("seed_late", "matvec_acc_v1's sum: TreeAccumulate, T 4, JOBS 2, its seed missing in "
          "cycles 1 to 3 and 8 to 9", [("sum", "TreeAccumulate", 1, 1, 2, 1)], [], 2, [4],
          valid=lambda c: (1, 0 if c in late else 1),
          comment=["each job's first beat waits for the seed (stall_in); its other beats do "
                   "not"])
    serial = [("mac", "Mac", 1, 1, 2), ("sum", "SerialAccumulate", 1, W, 1, 1)]
    write("seed_serial_late", f"mac (Mac, T 2) -> a wire -> sum (SerialAccumulate, span {W}, "
          "seeded, T 1), JOBS 2, sum's seed missing in cycles 1 to 4 and 7", serial, [0], 2,
          [2, 1], valid=lambda c: (1, 1, 0 if c in {1, 2, 3, 4, 7} else 1),
          comment=["sum reads its job's first beat lane by lane only once its seed is there; "
                   "mac holds its result"])
    write("seed_mac_late", "mac (Mac, T 4, seeded: its seed has the output's lanes) "
          "alone, JOBS 2, its seed missing in cycles 1 to 3 and 6 to 7",
          [("mac", "Mac", 1, 1, 3, 1)], [], 2, [4],
          valid=lambda c: (1, 1, 0 if c in {1, 2, 3, 6, 7} else 1),
          comment=["a seeded Mac waits for its seed on each job's first beat, as a seeded "
                   "fold; its other beats do not"])


def pack_cases():
    """The outer output's packer: a fold's one-lane result packed d_out to a word, its
    room the writer's ready only on a sending push. sum (TreeAccumulate, T 2) alone at d_out
    2, 4 and 8 (int32, int16, int8 results), JOBS 1 (a short word at once), 9 (a short last
    word) and 10 (whole words at d_out 2); the writer not ready while the packer fills; and dot
    3 (SimdLanes -> wire -> TreeAccumulate, T 2) at d_out 2 over 3 jobs."""
    sum_ = [("sum", "TreeAccumulate", 1, 1, 1)]
    for d in (2, 4, 8):
        for j in (1, 9, 10):
            write(f"pack_d{d}_j{j}", f"sum (TreeAccumulate, T 2), JOBS {j}, its result packed "
                  f"{d} to a word ({64 // d}-bit results)", sum_, [], j, [2],
                  valid=lambda c: (1,), d_out=d,
                  comment=["a word every d_out pushes, the run's last push sending a short one; "
                           "push n's result is -(n + 1), so a word shows its slices"])
    # writer not ready in cycles 4 and 5, during the first word's filling push and its sending
    # push: the filling push goes ahead, the sending one waits (stall_out)
    write("pack_d2_backpressure", "sum (TreeAccumulate, T 2), JOBS 4, packed 2 to a word, the "
          "writer not ready in cycles 3 to 5", sum_, [], 4, [2], valid=lambda c: (1,),
          ready=lambda c: 0 if c in (3, 4, 5) else 1, d_out=2,
          comment=["a filling push needs no room at the writer; a sending one waits for it"])
    dot3 = VARIANTS[3][0]
    write("pack_dot3_d2_j3", "dot 3 at N = 8, W = 4 (T = 2), JOBS 3, the sum packed 2 to a word",
          dot3, [0], 3, [1, 2], d_out=2,
          comment=["three results: one whole word, then a short one on the last push"])


def slice_cases():
    """The input's slicer: one word from the reader, d_in pops, low slice first, a word
    taken only while busy and shown the cycle after, the next taken on the last pop. sum
    (TreeAccumulate, T 2) alone, its input sliced 2, 4 and 8 (int32, int16, int8 lanes), JOBS
    3 and 2 (6 pops: whole words at 2, a short last word at 4; 4 pops of one word at 8); the
    reader without a word in cycles 3 to 5; the writer not ready in cycles 4 to 6;
    matvec_acc_v1's sum with its seed sliced 2; and dot 3 with a and b sliced 2 and the sum
    packed 2, matvec_v3's form at int8, W = 4."""
    sum_ = [("sum", "TreeAccumulate", 1, 1, 1)]
    for d, j in ((2, 3), (4, 3), (8, 2)):
        write(f"slice_d{d}_j{j}", f"sum (TreeAccumulate, T 2), JOBS {j}, its input sliced {d} "
              f"({64 // d}-bit lanes)", sum_, [], j, [2], valid=lambda c: (1,), d_in=(d,),
              comment=["the reader valid from cycle 0: the word is taken in cycle 1 (busy) and "
                       "popped from cycle 2; the run's last word may be left part popped"])
    write("slice_d2_reader_gap", "sum (TreeAccumulate, T 2), JOBS 3, its input sliced 2, the "
          "reader without a word in cycles 3 to 5", sum_, [], 3, [2],
          valid=lambda c: (0,) if c in (3, 4, 5) else (1,), d_in=(2,),
          comment=["the second word arrives late: the sum waits for it (stall_in)"])
    write("slice_d2_backpressure", "sum (TreeAccumulate, T 2), JOBS 3, its input sliced 2, the "
          "writer not ready in cycles 4 to 6", sum_, [], 3, [2], valid=lambda c: (1,),
          ready=lambda c: 0 if c in (4, 5, 6) else 1, d_in=(2,),
          comment=["the sum's head held (stall_out): no pop, the slicer keeps its word"])
    write("slice_seed_d2", "matvec_acc_v1's sum: TreeAccumulate, T 4, JOBS 3, its seed sliced 2",
          [("sum", "TreeAccumulate", 1, 1, 2, 1)], [], 3, [4], valid=lambda c: (1, 1),
          d_in=(1, 2), comment=["a seed popped on each job's first firing: a seed word "
                                "serves two jobs"])
    write("slice_dot3_d2_j2", "dot 3 at N = 8, W = 4 (T = 2), JOBS 2, a and b sliced 2, the "
          "sum packed 2 to a word", VARIANTS[3][0], [0], 2, [1, 2], d_out=2, d_in=(2, 2),
          comment=["matvec_v3 at int8, W = 4: both readers sliced, one cycle later than "
                   "pack_dot3"])
    write("slice_mac_bcast_d8", "mac (Mac, T 4, seeded), JOBS 2, its b sliced 8 and broadcast: "
          "mvt's half 2 at int8, a and the seed wired", [("mac", "Mac", 1, 1, 3, 1)],
          [], 2, [4], valid=lambda c: (1, 1, 1), d_in=(1, 8, 1),
          comment=["b's one word gives the 8 firings their y2[i], one a firing; the broadcast "
                   "is wires (each lane gets the pop), so the rule does not see it"])


def fork_cases():
    """Two chains on one reader, bicg's one pass at N = W: vmul (SimdLanes) -> a link ->
    sum (TreeAccumulate, T 1) gives q, one a row; mac (Mac, T = M) gives s once. A is forked to
    vmul.a and mac.a: its beat is taken only when both fire. vmul.b is p, mac.b r (broadcast in
    the datapath, so one lane to the rule). M = 4: JOBS 4 for q, 1 for s."""
    units = [("vmul", "SimdLanes", 0, 1, 2), ("sum", "TreeAccumulate", 1, 1, 0),
             ("mac", "Mac", 1, 1, 2)]
    fork = [[("vmul", 0), ("mac", 0)]]
    m, ts, jobs = 4, [1, 1, 4], [4, 1]
    for depth, form in ((1, "dot 2's buffer of depth 1"), (0, "dot 3's wire")):
        write(f"fork_d{depth}_m{m}", f"vmul -> {form} -> sum (q, JOBS {m}) and mac (s, T {m}, "
              f"JOBS 1), A forked to vmul.a and mac.a, M = {m}", units, None, jobs, ts,
              valid=lambda c: (1, 1, 1), ready=lambda c: (1, 1),
              links=[("vmul", "sum", depth)], forks=fork,
              comment=["with every input there both chains fire every cycle: the run is the "
                       "longer chain's alone"])
    both = dict(links=[("vmul", "sum", 1)], forks=fork)
    write("fork_r_late", f"the fork at M = {m}, depth 1, r (mac.b) missing in cycles 2 and 3",
          units, None, jobs, ts, valid=lambda c: (1, 1, 0 if c in (2, 3) else 1),
          ready=lambda c: (1, 1), comment=["mac cannot fire, so vmul waits for its fork too: A's "
                                           "beat stays with the reader (stall_in)"], **both)
    write("fork_p_late", f"the fork at M = {m}, depth 1, p (vmul.b) missing in cycle 3", units,
          None, jobs, ts, valid=lambda c: (1, 0 if c == 3 else 1, 1), ready=lambda c: (1, 1),
          comment=["vmul cannot fire, so mac waits for its fork"], **both)
    write("fork_a_late", f"the fork at M = {m}, depth 1, A missing in cycles 2 to 3", units,
          None, jobs, ts, valid=lambda c: (0 if c in (2, 3) else 1, 1, 1), ready=lambda c: (1, 1),
          comment=["neither fires (stall_in)"], **both)
    write("fork_q_backpressure", f"the fork at M = {m}, depth 1, q's writer not ready in cycles "
          "2 to 4", units, None, jobs, ts, valid=lambda c: (1, 1, 1),
          ready=lambda c: (0 if c in (2, 3, 4) else 1, 1),
          comment=["sum holds (stall_out), the buffer fills, vmul cannot give, so mac waits "
                   "for its fork"], **both)
    write("fork_s_backpressure", f"the fork at M = {m}, depth 1, s's writer not ready in cycles "
          "5 to 7", units, None, jobs, ts, valid=lambda c: (1, 1, 1),
          ready=lambda c: (1, 0 if c in (5, 6, 7) else 1),
          comment=["mac holds its one result (stall_out) after both chains have fired; q's "
                   "chain drains meanwhile"], **both)
    seeded = [("vmul", "SimdLanes", 0, 1, 2), ("sum", "TreeAccumulate", 1, 1, 1, 1),
              ("mac", "Mac", 1, 1, 3, 1)]
    write("fork_seeded", f"mvt's one pass at M = {m}, depth 1: sum seeded per row (x1), "
          "mac seeded once (x2), x2 missing in cycles 1 to 2", seeded, None, jobs, ts,
          valid=lambda c: (1, 1, 1, 1, 0 if c in (1, 2) else 1), ready=lambda c: (1, 1),
          comment=["mac's first beat waits for its seed, so vmul waits for its fork; sum's "
                   "seeds are there"], **both)


def join_cases():
    """gesummv's one group: x forked to two dot rows, mul_a (SimdLanes, A x) -> a wire -> sum_a
    (TreeAccumulate, T 2) and mul_b (B x) -> sum_b, both sums linked into axpby (SimdLanes, one
    lane: y = alpha tmp1 + beta tmp2), its first input sum_a's, its second sum_b's. N = 2 W:
    a row is 2 beats, JOBS 3 rows. Inputs A, x (forked to both muls) and B."""
    units = [("mul_a", "SimdLanes", 0, 1, 2), ("sum_a", "TreeAccumulate", 1, 1, 0),
             ("mul_b", "SimdLanes", 0, 1, 2), ("sum_b", "TreeAccumulate", 1, 1, 0),
             ("axpby", "SimdLanes", 0, 1, 0)]
    fork = [[("mul_a", 1), ("mul_b", 1)]]
    jobs, ts = 3, [1, 2, 1, 2, 1]

    def links(d_a=0, d_b=0):
        return [("mul_a", "sum_a", 0), ("sum_a", "axpby", d_a), ("mul_b", "sum_b", 0),
                ("sum_b", "axpby", d_b)]

    every = dict(valid=lambda c: (1, 1, 1), forks=fork)
    for d, form in ((0, "wires"), (1, "buffers of depth 1")):
        write(f"join_d{d}", f"gesummv's one group, both sums into the axpby over {form}, "
              f"JOBS {jobs}", units, None, jobs, ts, links=links(d, d), **every,
              comment=["both rows give in the same cycle: the axpby fires on each; the run is "
                       "a dot row's and the axpby's" + (" and the buffer's cycle" if d else "")])
    write("join_one_buffer", f"gesummv's one group, sum_a's link a buffer of depth 1, sum_b's a "
          f"wire, JOBS {jobs}", units, None, jobs, ts, links=links(1, 0), **every,
          comment=["sum_a's beat shows the cycle after its push: sum_b holds its row a cycle, "
                   "so mul_b cannot give and the fork waits: a cycle a row"])
    write("join_x_late", "the join, wires, x missing in cycles 2 and 3", units, None, jobs, ts,
          links=links(), valid=lambda c: (1, 0 if c in (2, 3) else 1, 1), forks=fork,
          comment=["neither mul fires (stall_in)"])
    write("join_b_late", "the join, wires, B missing in cycles 2 and 3", units, None, jobs, ts,
          links=links(), valid=lambda c: (1, 1, 0 if c in (2, 3) else 1), forks=fork,
          comment=["mul_b cannot fire, so mul_a waits for its fork"])
    write("join_backpressure", "the join, wires, y's writer not ready in cycles 3 to 5", units,
          None, jobs, ts, links=links(), valid=lambda c: (1, 1, 1),
          ready=lambda c: 0 if c in (3, 4, 5) else 1, forks=fork,
          comment=["the axpby holds (stall_out), so both sums hold their rows and the fork "
                   "waits"])
    write("join_two_readers", "the join without a fork: x read twice, mul_a's x missing in "
          "cycles 1 to 3", units, None, jobs, ts, links=links(),
          valid=lambda c: (1, 0 if c in (1, 2, 3) else 1, 1, 1),
          comment=["sum_b's first row waits, frozen, for sum_a's; mul_b then holds"])


def bank_cases():
    """A banked Mac with its r held: rows outer, each row of A N/W = ROWS beats,
    beat b into bank row b mod ROWS; a job of M rows gives ROWS results, one on each of its
    last ROWS firings. Alone, then as bicg's one pass in strips (the fork)."""
    m, rows = 3, 2
    mac = ("mac", "Mac", 1, 1, 2, False, {"rows": rows, "hold": [1]})
    write(f"bank_r{rows}_m{m}", f"mac with a bank of {rows} rows, r (b) held, M = {m}: T = "
          f"{m * rows}, one job", [mac], [], 1, [m * rows], valid=lambda c: (1, 1),
          comment=["each row of A is 2 beats, r taken on its first; the bank gives row 0 and "
                   "row 1 on the job's last 2 firings"])
    write(f"bank_r{rows}_r_late", f"the bank of {rows} rows, M = {m}, r missing in cycles 2 to 4",
          [mac], [], 1, [m * rows], valid=lambda c: (1, 0 if c in (2, 3, 4) else 1),
          comment=["r is needed only on a row's first firing: cycle 2 (row 0's second) fires "
                   "on the held r, cycle 3 (row 1's first) waits"])
    write(f"bank_r{rows}_s_backpressure", f"the bank of {rows} rows, M = {m}, two jobs, s's "
          "writer not ready in cycles 6 to 8", [mac], [], 2, [m * rows],
          valid=lambda c: (1, 1), ready=lambda c: 0 if c in (6, 7, 8) else 1,
          comment=["the first job's bank rows wait for the writer; the next job's first beats "
                   "wait while they hold"])
    units = [("vmul", "SimdLanes", 0, 1, 2), ("sum", "TreeAccumulate", 1, 1, 1, True),
             ("mac", "Mac", 1, 1, 2, False, {"rows": rows, "hold": [1]})]
    k = 2
    write(f"bank_fork_strips{k}", f"bicg's one pass in {k} strips at M = {m}, ROWS = {rows}: q's "
          f"sum T {rows} seeded from q (JOBS {k * m}), the mac T {m * rows} (JOBS {k}), A forked",
          units, None, [k * m, k], [1, rows, m * rows], valid=lambda c: (1, 1, 1, 1),
          ready=lambda c: (1, 1), links=[("vmul", "sum", 1)], forks=[[("vmul", 0), ("mac", 0)]],
          comment=["the heads fire alike, K·M·ROWS = 12 times; each strip's s comes on its "
                   "last row, q's partial each row"])
    seeded_bank_cases()
    atax_cases()


def atax_cases():
    """atax's one group, rows outer at W = 2, N = 4 (T = ROWS = 2), M = 3: vmul -> a buffer ->
    sum (t[i], one a row) -> a held buffer -> mac's broadcast input, taken on each row's first
    firing (the bank's rows). With A read again by mac's own reader, then forked to vmul and
    through a fork's buffer of depth D to mac: D = T + 2 runs as the second read, D = T
    stalls 2 cycles a row (D < T never ends: the rule test)."""
    m, rows = 3, 2
    vmul, sum_ = ("vmul", "SimdLanes", 0, 1, 2), ("sum", "TreeAccumulate", 1, 1, 0)
    ts = [1, rows, m * rows]
    links = [("vmul", "sum", 1), ("sum", "mac", 1, True)]
    write("atax_hold_link", f"atax's one group, A read twice, M = {m}, ROWS = {rows}: sum's "
          "t held over a buffer into mac's bank", [vmul, sum_, ("mac", "Mac", 1, 1, 1, False,
                                                                 {"rows": rows})],
          None, 1, ts, valid=lambda c: (1, 1, 1), links=links,
          comment=["mac's first firing waits for t[0]; t[i] is taken on row i's first firing, "
                   "so t[i + 1] enters the buffer as row i ends"])
    write("atax_hold_link_a_late", f"atax's one group, A read twice, M = {m}, ROWS = {rows}: "
          "mac's A late in cycles 6 to 8, row 0 open while t[1] waits in the buffer",
          [vmul, sum_, ("mac", "Mac", 1, 1, 1, False, {"rows": rows})], None, 1, ts,
          valid=lambda c: (1, 1, 0 if 6 <= c <= 8 else 1), links=links,
          comment=["row 0's second firing uses the t[0] it holds, not t[1] in the buffer; sum "
                   "holds t[2] until row 1 takes t[1]"])
    mac = ("mac", "Mac", 1, 1, 0, False, {"rows": rows})
    for depth, what in ((rows + 2, "full rate"), (rows, "2 cycles a row of stall")):
        write(f"atax_fork_buffer_d{depth}", f"atax's one pass, M = {m}, ROWS = {rows}: A forked "
              f"to vmul and through a buffer of depth {depth} to mac, {what}",
              [vmul, sum_, mac], None, 1, ts, valid=lambda c: (1, 1), links=links,
              forks=[[("vmul", 0)]], fork_links=[(0, "mac", depth)],
              comment=["vmul takes A's beat only when the buffer has room; mac pops it on each "
                       "firing, t[i] held for the row"])
    # t still from L1 (before its link): mac a chain of its own, joined by the fork's buffer
    write("atax_fork_buffer_two_chains", f"atax's one pass before t's link, M = {m}, ROWS = "
          f"{rows}: sum's chain gives t (JOBS {m}), mac's reads it from L1 (JOBS 1), A to mac "
          "through a buffer of depth 4", [vmul, sum_, ("mac", "Mac", 1, 1, 1, False,
                                                       {"rows": rows, "hold": [0]})],
          None, [m, 1], ts, valid=lambda c: (1, 1, 1), ready=lambda c: (1, 1),
          links=[("vmul", "sum", 1)], forks=[[("vmul", 0)]], fork_links=[(0, "mac", 4)],
          comment=["the fork's buffered branch joins the two chains: vmul takes A's beat when "
                   "the buffer has room, mac its t on each row's first firing"])


def seeded_bank_cases():
    """A seeded bank: the Mac's seed moves a beat a row, needed and taken on each of a
    job's first ROWS firings (first = d < ROWS), so row ρ starts from seed beat ρ; y2 held a row.
    Alone at R = 2 and 4, with a late seed, and as mvt's one pass (the fork)."""
    for rows, m, jobs in ((2, 3, 2), (4, 2, 1)):
        mac = ("mac", "Mac", 1, 1, 3, True, {"rows": rows, "hold": [1]})
        write(f"bank_seed_r{rows}", f"mac with a seeded bank of {rows} rows, b held, M = {m}: "
              f"T = {m * rows}, JOBS {jobs}", [mac], [], jobs, [m * rows],
              valid=lambda c: (1, 1, 1),
              comment=[f"each job's first {rows} firings take a seed beat, one a row; with "
                       "every seed there none waits"])
    rows, m = 4, 2
    mac = ("mac", "Mac", 1, 1, 3, True, {"rows": rows, "hold": [1]})
    write(f"bank_seed_r{rows}_late", f"the seeded bank of {rows} rows, M = {m}, JOBS 2, its seed "
          "missing in cycles 2 to 3, 7 and 10 to 11", [mac], [], 2, [m * rows],
          valid=lambda c: (1, 1, 0 if c in (2, 3, 7, 10, 11) else 1),
          comment=["a job's first ROWS firings wait for their seed beat (stall_in); a later "
                   "firing (cycle 7, row 1's second pass) does not"])
    units = [("vmul", "SimdLanes", 0, 1, 2), ("sum", "TreeAccumulate", 1, 1, 1, True),
             ("mac", "Mac", 1, 1, 3, True, {"rows": 2, "hold": [1]})]
    m, rows = 3, 2
    write("bank_fork_seeded", f"mvt's one pass at M = {m}, ROWS = {rows}: x1's sum T {rows} "
          f"seeded per row (JOBS {m}), x2's seeded bank T {m * rows} (JOBS 1), y2 held, A "
          "forked, x2's seed missing in cycle 2", units, None, [m, 1], [1, rows, m * rows],
          valid=lambda c: (1, 1, 1, 1, 0 if c == 2 else 1), ready=lambda c: (1, 1),
          links=[("vmul", "sum", 1)], forks=[[("vmul", 0), ("mac", 0)]],
          comment=["the bank's second first firing waits for its seed beat, so vmul waits for "
                   "its fork; x2's rows come on the job's last 2 firings"])


def halo_cases():
    """A halo: one stream cut into a unit's window taps by a halo link of H beats, which
    loads N + H times a run: H fill loads (the unit does not fire), then one load and one firing
    per source beat, then H flush loads of zeros (a firing each, the source not popped). The
    row blur alone (SimdLanes, L 0, T 1, its first tap the one outer input) at H = 1 (W >= 2)
    and H = 2 (W = 1), with a reader gap and through a slicer; gray -> a buffer or a wire ->
    the row blur, its halo fed by the link; and the writer not ready."""
    blur = [("blur", "SimdLanes", 0, 1, 1)]
    for held in (1, 2):
        write(f"halo_in_h{held}", f"the row blur alone, N = 6, its halo on its reader at H = "
              f"{held}", blur, [], 6, [1], valid=lambda c: (1,),
              halos=[{"to": "blur", "input": 0, "held": held}],
              comment=[f"{held} fill load(s), 6 - {held} loads and firings, {held} flush "
                       "load(s): N + H loads, N firings, the run H cycles longer than N"])
    write("halo_in_h2_gap", "the row blur alone, N = 6, H = 2, the reader without a beat in "
          "cycles 2 and 5 to 6", blur, [], 6, [1],
          valid=lambda c: (0,) if c in (2, 5, 6) else (1,),
          halos=[{"to": "blur", "input": 0, "held": 2}],
          comment=["a fill load and a steady firing each wait for the source (stall_in); the "
                   "flush needs no source"])
    write("halo_in_backpressure", "the row blur alone, N = 6, H = 1, the writer not ready in "
          "cycles 1 to 2 and 5 to 6", blur, [], 6, [1], valid=lambda c: (1,),
          ready=lambda c: 0 if c in (1, 2, 5, 6) else 1,
          halos=[{"to": "blur", "input": 0, "held": 1}],
          comment=["a fill load needs no room, so the first load goes ahead (busy); a firing's "
                   "load waits with it (stall_out), the source not popped"])
    write("halo_slice_d4", "the row blur alone, N = 6, H = 2, its halo's source sliced 4 (16-bit "
          "lanes, W = 1)", blur, [], 6, [1], valid=lambda c: (1,),
          d_in=(4,), halos=[{"to": "blur", "input": 0, "held": 2}],
          comment=["the slicer pops on the halo's source pops: the fill's and the steady "
                   "firings', none in the flush"])
    gray = ("gray", "SimdLanes", 0, 1, 1)
    for depth, what in ((1, "a buffer of depth 1"), (0, "a wire")):
        write(f"halo_link_d{depth}", f"gray -> {what} -> the row blur, N = 6, the halo on the "
              "link at H = 1", [gray, ("blur", "SimdLanes", 0, 1, 0)], [depth], 6, [1, 1],
              valid=lambda c: (1,), halos=[{"to": "blur", "input": "link", "held": 1}],
              comment=["gray fires N times: the halo's load pops the link (its fill too), the "
                       "flush does not"])
    write("halo_link_d0_backpressure", "gray -> a wire -> the row blur, N = 6, H = 2, the writer "
          "not ready in cycles 4 to 5", [gray, ("blur", "SimdLanes", 0, 1, 0)], [0], 6, [1, 1],
          valid=lambda c: (1,), ready=lambda c: 0 if c in (4, 5) else 1,
          halos=[{"to": "blur", "input": "link", "held": 2}],
          comment=["the blur holds (stall_out): no load, so gray holds its result on the wire"])


def cycle_lines(name):
    """A case file's cycle lines, comments dropped."""
    text = (HERE / "cases" / f"{name}.txt").read_text().split("\ncycles\n", 1)[1]
    return [x.split("#", 1)[0].rstrip() for x in text.splitlines()]


def positions(copies, strides, lane, lanes):
    """Each (copy, lane)'s element of a beat, copies outermost level first, the lane
    fastest: l * lane + sum c_i * strides[i]."""
    pos = [0]
    for count, st in zip(copies, strides):
        pos = [p + c * st for p in pos for c in range(count)]
    return [p + k * lane for p in pos for k in range(lanes)]


def beat_of(per_copy, copies, strides, lane, lanes):
    """The beat a map makes of each copy's lanes (per_copy[c][l], copy-major): element
    pos(c, l) holds it; a shared or broadcast element is the same for its copies or lanes."""
    pos = positions(copies, strides, lane, lanes)
    beat = [None] * (max(pos) + 1)
    for i, p in enumerate(pos):
        x = int(per_copy[i // lanes][i % lanes])
        assert beat[p] in (None, x), "a shared element differs between its copies"
        beat[p] = x
    return beat


def copy_lines(copies, types, beats, feeds, results):
    """The copy header lines (README.md): copies, each unit's lanes and types, each outer port's
    beat map, each outer input's beats and each output's pushes, element by element."""
    out = ["copies " + " ".join(map(str, copies))]
    out += [f"lanes {u} {w} in {' '.join(ins)} out {o} at {at}" + (f" op {op}" if op else "")
            for u, w, ins, o, at, op in types]
    for (u, port, j), (strides, lane) in beats.items():
        where = f"in {j}" if port == "in" else "out"
        out.append(f"beat {u} {where} {' '.join(map(str, strides))} lane {lane}")
    out += [f"feed {u} {j} " + " ".join(map(str, v)) for (u, j), v in feeds.items()]
    out += [f"result {u} " + " ".join(map(str, v)) for u, v in results.items()]
    return out


def copy_cases():
    """Copies change no control: each case's cycle lines are its uncopied group's (a
    twin's file where there is one), and its data is per copy, routed by the beat maps. The
    inner array (matmul_v4) at 2 x 2 copies of a dot of 4 lanes over a wire, A shared over n and
    B over m; three levels of a SimdLanes add; the outer array (matmul_v3) as a bank Mac copied 4
    times, a broadcast, held and sliced on one channel per copy; a buffer of depth 1 per copy."""
    rng = np.random.default_rng(217)
    i8 = lambda *shape: rng.integers(-128, 128, size=shape)  # noqa: E731
    flat = lambda beats: [x for b in beats for x in b]  # noqa: E731

    # matmul_v4's group: copies (m, n), lanes k; M = 2, N = 4, K = 8: JOBS 2 blocks, T 2
    m_u, n_u, k_u, M, N, K = 2, 2, 4, 2, 4, 8
    A, B = i8(M, K), i8(K, N)
    C = A.astype(np.int64) @ B
    cp = [m_u, n_u]
    a, b = {"strides": [k_u, 0], "lane": 1}, {"strides": [0, 1], "lane": n_u}
    fa, fb, res = [], [], []
    for blk in range(M // m_u * N // n_u):
        i0, j0 = blk // (N // n_u) * m_u, blk % (N // n_u) * n_u
        for kt in range(K // k_u):
            ks = range(kt * k_u, (kt + 1) * k_u)
            per = [(i0 + m, j0 + n) for m in range(m_u) for n in range(n_u)]
            fa.append(beat_of([[A[i, k] for k in ks] for i, _ in per], cp, a["strides"], 1, k_u))
            fb.append(beat_of([[B[k, j] for k in ks] for _, j in per], cp, b["strides"], n_u,
                              k_u))
        res.append(beat_of([[C[i, j]] for i, j in per], cp, [n_u, 1], 0, 1))
    write("copy_dot3_2x2", "matmul_v4's group at M = 2, N = 4, K = 8: mul (SimdLanes, int8 to "
          "int32) -> a wire -> sum (TreeAccumulate, T 2) at 2 x 2 copies (m, n) of 4 lanes (k), "
          "JOBS 2 blocks", VARIANTS[3][0], [0], 2, [1, 2],
          comment=["A shared over n (beat {[4, 0], 1}), B over m ({[0, 1], 2}: the copies "
                   "inside each row of B), C's block one lane a copy ({[2, 1], 0}); the control "
                   "is dot3_n8_j2's"],
          header=copy_lines(cp, [("mul", k_u, ["int8", "int8"], "int32", "int32", "mul"),
                                ("sum", k_u, ["int32"], "int32", "int32", "add")],
                           {("mul", "in", 0): (a["strides"], 1),
                            ("mul", "in", 1): (b["strides"], n_u),
                            ("sum", "out", 0): ([n_u, 1], 0)},
                           {("mul", 0): flat(fa), ("mul", 1): flat(fb)}, {"sum": flat(res)}))
    assert cycle_lines("copy_dot3_2x2") == cycle_lines("dot3_n8_j2")

    # three levels of a SimdLanes add, 2 lanes of int16: a distributed with the copies fastest
    # ({[4, 2, 1], 8}), b shared over the middle level ({[2, 0, 1], 4}), out copy-major
    cp, w, jobs = [2, 2, 2], 2, 3
    a_map, b_map, o_map = ([4, 2, 1], 8), ([2, 0, 1], 4), ([8, 4, 2], 1)
    xa = rng.integers(-2 ** 14, 2 ** 14, size=(jobs, 8, w))
    xb = rng.integers(-2 ** 14, 2 ** 14, size=(jobs, 2, 2, w))  # per (c0, c2)
    fa, fb, res = [], [], []
    for f in range(jobs):
        copies = [(c0, c1, c2) for c0 in range(2) for c1 in range(2) for c2 in range(2)]
        pa = [xa[f, c0 * 4 + c1 * 2 + c2] for c0, c1, c2 in copies]
        pb = [xb[f, c0, c2] for c0, _, c2 in copies]
        fa.append(beat_of(pa, cp, *a_map, w))
        fb.append(beat_of(pb, cp, *b_map, w))
        res.append(beat_of([x + y for x, y in zip(pa, pb)], cp, *o_map, w))
    write("copy_add_2x2x2", "a SimdLanes add (int16, 2 lanes) alone at 2 x 2 x 2 copies, JOBS 3",
          [("add", "SimdLanes", 0, 1, 2)], [], jobs, [1], valid=lambda c: (1, 1),
          comment=["a's lanes 8 elements apart, the copies fastest; b shared over the middle "
                   "level; the output copy-major"],
          header=copy_lines(cp, [("add", w, ["int16", "int16"], "int16", "int16", "add")],
                           {("add", "in", 0): a_map, ("add", "in", 1): b_map,
                            ("add", "out", 0): o_map},
                           {("add", 0): flat(fa), ("add", 1): flat(fb)}, {"add": flat(res)}))

    # matmul_v3's shape: a bank Mac (2 rows of 4 lanes, int8 to int32) copied over 4 rows of C;
    # a = A[m, k] one element a copy ({[1], 0}), broadcast and held a row, sliced 8 on one
    # channel per copy; b = B[k, row * 4 + l] shared ({[0], 1}); C's rows ({[4], 1})
    m_u, w, rows, K, jobs = 4, 4, 2, 4, 2
    A, B = i8(jobs, m_u, K), i8(jobs, K, rows * w)
    fa, fb, res = [], [], []
    for j in range(jobs):
        for k in range(K):
            fa.append(beat_of([[A[j, m, k]] * w for m in range(m_u)], [m_u], [1], 0, w))
            for r in range(rows):
                fb.append(beat_of([B[j, k, r * w:(r + 1) * w]] * m_u, [m_u], [0], 1, w))
        Cj = A[j].astype(np.int64) @ B[j]
        for r in range(rows):
            res.append(beat_of([Cj[m, r * w:(r + 1) * w] for m in range(m_u)], [m_u], [w], 1,
                               w))
    write("copy_bank_x4_d8", "matmul_v3's shape: a bank Mac (2 rows, 4 lanes, int8 to int32) "
          "at 4 copies, JOBS 2 of T 8, a broadcast, held a row and sliced 8 on one channel per "
          "copy", [("mac", "Mac", 1, 1, 2, 0, {"rows": rows, "hold": (0,)})], [], jobs,
          [rows * K], valid=lambda c: (1, 1), d_in=(8, 1),
          comment=["one word a channel serves both jobs' 8 takes; the slicers pop together"],
          header=copy_lines([m_u], [("mac", w, ["int8", "int8"], "int32", "int32", "")],
                           {("mac", "in", 0): ([1], 0), ("mac", "in", 1): ([0], 1),
                            ("mac", "out", 0): ([w], 1)},
                           {("mac", 0): flat(fa), ("mac", 1): flat(fb)}, {"mac": flat(res)}))

    # a buffer of depth 1 per copy: dot 2 (mul -> a buffer -> sum, T 2) at 2 copies, a two-row
    # matvec: a a row each ({[4], 1}), b shared ({[0], 1}), one result a copy ({[1], 0})
    w, T, jobs = 4, 2, 2
    A, x = i8(jobs, 2, T * w), i8(jobs, T * w)
    fa, fb, res = [], [], []
    for j in range(jobs):
        for t in range(T):
            fa.append(beat_of([A[j, c, t * w:(t + 1) * w] for c in range(2)], [2], [w], 1, w))
            fb.append(beat_of([x[j, t * w:(t + 1) * w]] * 2, [2], [0], 1, w))
        res.append(beat_of([[A[j, c] @ x[j]] for c in range(2)], [2], [1], 0, 1))
    write("copy_dot2_x2_d1", "dot 2 at N = 8 (T 2), JOBS 2, at 2 copies: mul -> a buffer of "
          "depth 1 per copy -> sum", VARIANTS[2][0], [1], jobs, [1, T],
          comment=["the buffers load and pop together, one occupancy column; the control is "
                   "dot2_n8_j2's"],
          header=copy_lines([2], [("mul", w, ["int8", "int8"], "int32", "int32", "mul"),
                                 ("sum", w, ["int32"], "int32", "int32", "add")],
                           {("mul", "in", 0): ([w], 1), ("mul", "in", 1): ([0], 1),
                            ("sum", "out", 0): ([1], 0)},
                           {("mul", 0): flat(fa), ("mul", 1): flat(fb)}, {"sum": flat(res)}))
    assert cycle_lines("copy_dot2_x2_d1") == cycle_lines("dot2_n8_j2")


def types_cases():
    """Ports of several types over the tasks (dtypes), each through its retyper: the unit built
    at the widest type, the streamer's beat at the task's. The inner array at 2 x 4 copies (m,
    n) of 4 lanes (k): mul's a of int16 and int8 (one map), sum's out of int32 and int8 (the
    int8 beat column-major, {[1, 2], 0}), in its two tasks, e @ v (a int16, out int32) and x @ w
    (a int8, out int8, the low bits); a SimdLanes add's a of uint16 and uint8 at its uint8 task
    (zero-extended)."""
    rng = np.random.default_rng(229)
    flat = lambda beats: [x for b in beats for x in b]  # noqa: E731
    m_u, n_u, k_u, M, N, K = 2, 4, 4, 4, 4, 8
    cp = [m_u, n_u]
    a_map, b_map, o_maps = ([k_u, 0], 1), ([0, 1], n_u), {"int32": ([n_u, 1], 0),
                                                          "int8": ([1, m_u], 0)}
    for a_t, o_t in (("int16", "int32"), ("int8", "int8")):
        info = np.iinfo(a_t)
        A = rng.integers(info.min, info.max, size=(M, K), endpoint=True)
        B = rng.integers(-128, 128, size=(K, N))
        C = (A.astype(np.int64) @ B).astype(o_t)
        fa, fb, res = [], [], []
        for blk in range(M // m_u * N // n_u):
            i0, j0 = blk // (N // n_u) * m_u, blk % (N // n_u) * n_u
            per = [(i0 + m, j0 + n) for m in range(m_u) for n in range(n_u)]
            for kt in range(K // k_u):
                ks = range(kt * k_u, (kt + 1) * k_u)
                fa.append(beat_of([[A[i, k] for k in ks] for i, _ in per], cp, *a_map, k_u))
                fb.append(beat_of([[B[k, j] for k in ks] for _, j in per], cp, *b_map, k_u))
            res.append(beat_of([[C[i, j]] for i, j in per], cp, *o_maps[o_t], 1))
        a_task, o_task = int(a_t == "int8"), int(o_t == "int8")
        name = f"copy_types_a{a_t[3:]}_out{o_t[3:]}"
        write(name, f"the inner array at M = {M}, N = {N}, K = {K}: mul (SimdLanes, a int16 or "
              f"int8, b int8, to int32) -> a wire -> sum (TreeAccumulate, T 2, out int32 or "
              f"int8) at 2 x 4 copies (m, n) of 4 lanes (k), JOBS 2 blocks: a at {a_t}, out at "
              f"{o_t}", VARIANTS[3][0], [0], 2, [1, 2],
              comment=[f"a's task type {a_task} ({a_t}, a beat of {(2, 1)[a_task]} word(s)), "
                       f"out's {o_task} ({o_t}, {(4, 1)[o_task]} word(s)); the unit works at "
                       "int16 and int32; the control is dot3_n8_j2's"],
              header=copy_lines(cp, [("mul", k_u, ["int16", "int8"], "int32", "int32", "mul"),
                                     ("sum", k_u, ["int32"], "int32", "int32", "add")],
                                {("mul", "in", 0): a_map, ("mul", "in", 1): b_map,
                                 ("sum", "out", 0): o_maps["int32"]},
                                {("mul", 0): flat(fa), ("mul", 1): flat(fb)}, {"sum": flat(res)})
              + ["dtypes mul in 0 int16 int8", "tbeat mul in 0 1 4 0 lane 1",
                 f"task mul in 0 {a_task}", "dtypes sum out int32 int8",
                 "tbeat sum out 1 1 2 lane 0", f"task sum out {o_task}"])
        assert cycle_lines(name) == cycle_lines("dot3_n8_j2")

    # a SimdLanes add, 4 lanes at 2 copies ({[4], 1}), a of uint16 and uint8 at its uint8 task
    cp, w, jobs = [2], 4, 3
    xa = rng.integers(0, 256, size=(jobs, 2, w))
    xb = rng.integers(0, 2 ** 16, size=(jobs, 2, w))
    fa = [beat_of(xa[f], cp, [w], 1, w) for f in range(jobs)]
    fb = [beat_of(xb[f], cp, [w], 1, w) for f in range(jobs)]
    res = [beat_of((xa[f] + xb[f]) % 2 ** 16, cp, [w], 1, w) for f in range(jobs)]
    write("copy_types_add_u8", "a SimdLanes add (uint16, 4 lanes) alone at 2 copies, JOBS 3: a "
          "of uint16 and uint8 at uint8", [("add", "SimdLanes", 0, 1, 2)], [], jobs, [1],
          valid=lambda c: (1, 1),
          comment=["a's uint8 beat (1 word) zero-extended into the unit's uint16 beat (2 words)"],
          header=copy_lines(cp, [("add", w, ["uint16", "uint16"], "uint16", "uint16", "add")],
                            {("add", "in", 0): ([w], 1), ("add", "in", 1): ([w], 1),
                             ("add", "out", 0): ([w], 1)},
                            {("add", 0): flat(fa), ("add", 1): flat(fb)}, {"add": flat(res)})
          + ["dtypes add in 0 uint16 uint8", "tbeat add in 0 1 4 lane 1", "task add in 0 1"])

    # a SimdLanes mul, 4 lanes at 2 copies ({[4], 1}), a of int32 and int8, b int32, out int32,
    # in each task: at int8 a's lanes are below zero half the time, so each product (all 32 bits
    # kept) shows whether a was sign-extended
    rng = np.random.default_rng(2291)
    i32 = np.iinfo(np.int32)
    wrap = lambda x: (x + 2 ** 31) % 2 ** 32 - 2 ** 31  # noqa: E731
    for a_t in ("int32", "int8"):
        info = np.iinfo(a_t)
        xa = rng.integers(info.min, info.max, size=(jobs, 2, w), endpoint=True)
        xb = rng.integers(i32.min, i32.max, size=(jobs, 2, w), endpoint=True)
        assert (xa < 0).any() and (xa >= 0).any()
        fa = [beat_of(xa[f], cp, [w], 1, w) for f in range(jobs)]
        fb = [beat_of(xb[f], cp, [w], 1, w) for f in range(jobs)]
        res = [beat_of(wrap(xa[f].astype(object) * xb[f].astype(object)), cp, [w], 1, w)
               for f in range(jobs)]
        a_task = int(a_t == "int8")
        write(f"copy_types_mul_a{a_t[3:]}", f"a SimdLanes mul (int32, 4 lanes) alone at 2 copies, "
              f"JOBS 3: a of int32 and int8 at {a_t}, b int32, out int32", [("mul", "SimdLanes",
              0, 1, 2)], [], jobs, [1], valid=lambda c: (1, 1),
              comment=[f"a's task type {a_task} ({a_t}, a beat of {(4, 1)[a_task]} word(s))"
                       + (", each lane sign-extended into the unit's int32: a below zero gives "
                          "a product below zero for b above it" if a_task else "")],
              header=copy_lines(cp, [("mul", w, ["int32", "int32"], "int32", "int32", "mul")],
                                {("mul", "in", 0): ([w], 1), ("mul", "in", 1): ([w], 1),
                                 ("mul", "out", 0): ([w], 1)},
                                {("mul", 0): flat(fa), ("mul", 1): flat(fb)}, {"mul": flat(res)})
              + ["dtypes mul in 0 int32 int8", "tbeat mul in 0 1 4 lane 1",
                 f"task mul in 0 {a_task}"])


def main():
    table = {}
    for v, (units, depth, fold) in VARIANTS.items():
        for n in (8, 16):
            t = n // W
            for j in (1, 2):
                ts = [t, 1] if fold == "mac" else [1, t]
                link = "a buffer of depth 1" if depth else "a wire"
                total = write(f"dot{v}_n{n}_j{j}", f"dot {v} at N = {n}, W = {W} (T = {t}), "
                              f"JOBS {j}: {units[0][0]} -> {link} -> {units[1][1]} {units[1][0]}",
                              units, [depth], j, ts, formula_total=formula(v, t, j),
                              comment=[f"busy cycles E - s = {formula(v, t, j)}"])
                table[(v, t, j)] = total
    u4, u6 = VARIANTS[4][0], VARIANTS[6][0]
    write("dot4_backpressure", "dot 4 at N = 8 (T = 2), JOBS 2, the writer not ready in "
          "cycles 4 and 5", u4, [0], 2, [2, 1], ready=lambda c: 0 if c in (4, 5) else 1,
          comment=["sum's head held two cycles (stall_out); mac holds its result behind it"])
    write("dot6_input_gap", "dot 6 at N = 16 (T = 4), JOBS 2, reader a without a beat in "
          "cycle 3", u6, [1], 2, [4, 1], valid=lambda c: (0, 1) if c == 3 else (1, 1),
          comment=["mac waits a cycle for a (stall_in while nothing else fires)"])
    # SerialAccumulate at lanes 1 (span 1): it reads (and fires) once per beat
    for v, seed in ((5, 5), (6, 6)):
        units = [("mac", "Mac", 1, 1, 2), ("sum", "SerialAccumulate", 1, 1, 0)]
        depth, t, j = VARIANTS[v][1], 4, 2
        link = "a buffer of depth 1" if depth else "a wire"
        write(f"dot{v}_w1_j{j}", f"dot {v} at N = 4, W = 1 (T = {t}), JOBS {j}: mac -> {link} "
              f"-> SerialAccumulate sum at span 1", units, [depth], j, [t, 1],
              formula_total=formula(v, t, j, 1),
              comment=[f"busy cycles E - s = {formula(v, t, j, 1)}",
                       f"random int64 data (numpy seed {seed}); each job's sum of a * b"],
              data=dot_data(seed, j, t, 1))
    write("dot4_jobs0", "dot 4, JOBS 0: the empty run, ignored; busy never rises", u4, [0], 0,
          [2, 1], comment=["the shell ends it in its own cycle (tests/snax/shell)"])
    # a pipelined SimdLanes (stages 4, a recip's divider): its four registers move with its
    # valid bits and hold while its head has no room, the writer not ready in cycles 7 to 9
    piped = [("mul", "SimdLanes", 4, 1, 2), ("sum", "TreeAccumulate", 1, 1, 0)]
    for depth, seed in ((0, 7), (1, 8)):
        link = "a buffer of depth 1" if depth else "a wire"
        write(f"pipe_l4_d{depth}_backpressure", f"dot 3's shape with mul at L 4 (SimdLanes, "
              f"stages 4) -> {link} -> sum (T 2), JOBS 3, the writer not ready in cycles 7 to 9",
              piped, [depth], 3, [1, 2], ready=lambda c: 0 if 7 <= c <= 9 else 1,
              comment=[f"random int64 data (numpy seed {seed}); each job's sum of a * b"],
              data=dot_data(seed, 3, 2, W))
    seed_cases()
    pack_cases()
    slice_cases()
    fork_cases()
    join_cases()
    bank_cases()
    hold_beats_cases()
    halo_cases()
    copy_cases()
    types_cases()
    print("T, J | " + " | ".join(f"dot {v}" for v in VARIANTS))
    for t in (2, 4):
        for j in (1, 2):
            print(f"{t}, {j} | " + " | ".join(str(table[(v, t, j)]) for v in VARIANTS))


if __name__ == "__main__":
    main()
