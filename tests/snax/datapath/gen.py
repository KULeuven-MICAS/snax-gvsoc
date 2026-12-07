#
# Copyright 2026 KU Leuven.
# Licensed under the Apache License, Version 2.0, see LICENSE for details.
# SPDX-License-Identifier: Apache-2.0
#

"""Writes vectors.txt, the datapath classes' vectors (README.md), from NumPy.

    python3 gen.py        (with NumPy; the tb itself needs no Python)

Each test drives one datapath of snax/snax_datapath.hpp cycle by cycle: per
cycle the enables and the inputs, and the output eval must give (its
registers before the cycle's clock edge). The expected values come from
NumPy's integer arithmetic (astype, wrapping), each datapath's rule written
here as snax-forge's contract states it, not from the C++. The random tests use a fixed seed,
so the file is the same every time.
"""

from pathlib import Path

import numpy as np

HERE = Path(__file__).resolve().parent
RNG = np.random.default_rng(2026)
NP = {f"{s}int{w}": getattr(np, f"{s}int{w}") for w in (8, 16, 32, 64) for s in ("", "u")}


def rand(dtype: str, n: int) -> np.ndarray:
    info = np.iinfo(NP[dtype])
    return RNG.integers(info.min, info.max, n, dtype=NP[dtype], endpoint=True)


def wrap(v, dtype: str):
    return np.asarray(v).astype(NP[dtype])


class Test:
    def __init__(self, name, datapath, ins, op_t, out_t, lanes, **kw):
        self.lines = [f"test {name}", f"datapath {datapath}", f"in {' '.join(ins)}",
                      f"optype {op_t}", f"out {out_t}", f"lanes {lanes}"]
        self.lines += [f"{k} {int(v) if isinstance(v, bool) else v}" for k, v in kw.items()]
        self.ins, self.op_t, self.out_t, self.lanes = ins, op_t, out_t, lanes

    def step(self, en, values, out, row=None, drain=None, advance=None):
        fire, first, read, lane, eon, load, ws, rs = en
        ins = " ; ".join(" ".join(str(int(x)) for x in v) for v in values)
        o = " ".join(str(int(x)) for x in np.atleast_1d(out))
        # a bank's row and drain: the row a firing adds into, the row the output shows; then a
        # pipelined SimdLanes' advance: its registers move (else its en does)
        r = "" if row is None else f" {row} {drain}"
        r += "" if advance is None else f" {int(advance)}"
        self.lines.append(f"step {int(fire)} {int(first)} {int(read)} {lane} {int(eon)} {int(load)} "
                          f"{ws} {rs}{r} : {ins} => {o}")

    def text(self):
        return "\n".join(self.lines) + "\n"


EN0 = (0, 0, 0, 0, 0, 0, 0, 0)


def en(fire=0, first=0, read=0, lane=0, e=0, load=0, ws=0, rs=0):
    return (fire, first, read, lane, e, load, ws, rs)


def simd(name, op, t_a, t_b, t_out, lanes, steps=6, op_t=None):
    """A two-stream SimdLanes at op_t, by default the inputs' result type; a wider op_t is a
    kernel's cast (int32(a) * int32(b): the exact product of int8 inputs)."""
    T = np.result_type(NP[t_a], NP[t_b]) if op_t is None else np.dtype(NP[op_t])
    t = Test(name, "SimdLanes", [t_a, t_b], T.name, t_out, lanes, op=op)
    for _ in range(steps):
        a, b = rand(t_a, lanes), rand(t_b, lanes)
        x, y = a.astype(T), b.astype(T)
        r = {"add": x + y, "sub": x - y, "mul": x * y, "min": np.minimum(x, y),
             "max": np.maximum(x, y), "xor": x ^ y}[op]
        t.step(en(fire=1), [a, b], wrap(r, t_out))
    return t


def simd_k(name, op, t_a, t_out, lanes, k, steps=6):
    """A one-stream SimdLanes: op(a, k) at a's type, k its constant (the header's `k`)."""
    t = Test(name, "SimdLanes", [t_a], t_a, t_out, lanes, op=op, k=k)
    y = NP[t_a](k)
    for _ in range(steps):
        a = rand(t_a, lanes)
        r = {"add": a + y, "sub": a - y, "mul": a * y, "min": np.minimum(a, y),
             "max": np.maximum(a, y)}[op]
        t.step(en(fire=1), [a], wrap(r, t_out))
    return t


def axpby(name, t_a, t_b, t_out, lanes, k1, k2, steps=6):
    """SimdLanes at axpby: k1 * a + k2 * b at the inputs' result type (k2 None: + b), each of
    k1 and k2 an int (baked, the header's) or "csr" (read from its CSR: a random value set
    before every other step, `set`)."""
    T = np.result_type(NP[t_a], NP[t_b])
    kw = {"op": "axpby", "k1": k1} | ({} if k2 is None else {"k2": k2})
    t = Test(name, "SimdLanes", [t_a, t_b], T.name, t_out, lanes, **kw)
    now = {s: None for s, v in (("k1", k1), ("k2", k2)) if v == "csr"}
    for i in range(steps):
        for s in now:
            if i % 2 == 0:
                now[s] = int(rand(T.name, 1)[0])
                t.lines.append(f"set {s} {now[s]}")
        c1 = T.type(now.get("k1", k1) if k1 == "csr" else k1)
        a, b = rand(t_a, lanes), rand(t_b, lanes)
        x, y = a.astype(T), b.astype(T)
        scaled = y if k2 is None else T.type(now["k2"] if k2 == "csr" else k2) * y
        t.step(en(fire=1), [a, b], wrap(c1 * x + scaled, t_out))
    return t


def simd_kcsr(name, op, t_a, lanes, steps=6, t_op=None):
    """A one-stream SimdLanes with k read from its CSR (kcsr): a random k set before each step;
    the op at t_op (a's type unless given: a wider one holds a, gesummv's int8 scale by an int32
    alpha), out at t_op."""
    t_op = t_op or t_a
    t = Test(name, "SimdLanes", [t_a], t_op, t_op, lanes, op=op)
    t.lines.append("kcsr")
    for _ in range(steps):
        k = int(rand(t_op, 1)[0])
        t.lines.append(f"set k {k}")
        a, y = rand(t_a, lanes), NP[t_op](k)
        x = a.astype(NP[t_op])
        r = {"add": x + y, "sub": x - y, "mul": x * y, "min": np.minimum(x, y),
             "max": np.maximum(x, y)}[op]
        t.step(en(fire=1), [a], wrap(r, t_op))
    return t


def rand_edges(dtype: str, n: int) -> np.ndarray:
    """rand's values, one in four at the type's min, max, 0 or -1 (all ones)."""
    info = np.iinfo(NP[dtype])
    v = rand(dtype, n)
    edge = RNG.random(n) < 0.25
    pick = RNG.choice(np.array([info.min, info.max, 0, -1 if info.min < 0 else info.max],
                               dtype=NP[dtype]), n)
    return np.where(edge, pick, v).astype(NP[dtype])


def d_max(dtype: str) -> int:
    """The largest power of two the type holds: 2^(w-1), or 2^(w-2) signed."""
    info = np.iinfo(NP[dtype])
    return 1 << (info.bits - (2 if info.min < 0 else 1))


def requant(name, t_a, t_op, t_out, lanes, d, lo, hi, steps=6):
    """SimdLanes at requant: min(max(a // d, lo), hi) at t_op, d, lo and hi baked; NumPy's
    floor division."""
    T = NP[t_op]
    t = Test(name, "SimdLanes", [t_a], t_op, t_out, lanes, op="requant", d=d, lo=lo, hi=hi)
    for _ in range(steps):
        a = rand_edges(t_a, lanes)
        r = np.minimum(np.maximum(a.astype(T) // T(d), T(lo)), T(hi))
        t.step(en(fire=1), [a], wrap(r, t_out))
    return t


def axpbypcz(name, t_in, t_op, t_out, lanes, ks, d, steps=6):
    """SimdLanes at axpbypcz: (k1 * a + k2 * b + k3 * c) // d at t_op, each k an int (baked),
    None (unset: the input itself) or "csr" (read from its CSR: a random value set before every
    other step); d baked."""
    T = NP[t_op]
    kw = {"op": "axpbypcz"} | {f"k{i + 1}": k for i, k in enumerate(ks) if k is not None}
    t = Test(name, "SimdLanes", [t_in] * 3, t_op, t_out, lanes, **kw, d=d)
    now = {f"k{i + 1}": None for i, k in enumerate(ks) if k == "csr"}
    for i in range(steps):
        for s in now:
            if i % 2 == 0:
                now[s] = int(rand_edges(t_op, 1)[0])
                t.lines.append(f"set {s} {now[s]}")
        xs = [rand_edges(t_in, lanes) for _ in range(3)]
        terms = [x.astype(T) if k is None else T(now[f"k{j + 1}"] if k == "csr" else k) * x.astype(T)
                 for j, (x, k) in enumerate(zip(xs, ks))]
        t.step(en(fire=1), xs, wrap((terms[0] + terms[1] + terms[2]) // T(d), t_out))
    return t


def threshold(name, t_a, t_op, t_out, lanes, k, hi, steps=6):
    """SimdLanes at threshold: hi * min(max(a - k + 1, 0), 1) at t_op, wrapping; k an int (baked)
    or "csr" (a random value set before each step), hi baked."""
    T = NP[t_op]
    t = Test(name, "SimdLanes", [t_a], t_op, t_out, lanes, op="threshold",
             **({} if k == "csr" else {"k": k}), hi=hi)
    if k == "csr":
        t.lines.append("kcsr")
    for _ in range(steps):
        kv = k
        if k == "csr":
            kv = int(rand_edges(t_op, 1)[0])
            t.lines.append(f"set k {kv}")
        a = rand_edges(t_a, lanes)
        delta = a.astype(T) - T(kv) + T(1)
        t.step(en(fire=1), [a], wrap(T(hi) * np.minimum(np.maximum(delta, T(0)), T(1)), t_out))
    return t


def worked():
    """The options' worked lanes, each checked against NumPy here."""
    out = []
    t = Test("requant_worked", "SimdLanes", ["int32"], "int32", "int8", 2, op="requant", d=1024,
             lo=0, hi=127)
    a = np.array([150000, -5000], np.int32)
    r = np.minimum(np.maximum(a // np.int32(1024), np.int32(0)), np.int32(127)).astype(np.int8)
    assert r.tolist() == [127, 0], r
    t.step(en(fire=1), [a], r)
    out.append(t)
    for name, ks, d, x, want in (("gray", (77, 150, 29), 256, (200, 100, 50), 124),
                                 ("blur", (None, 2, None), 4, (10, 20, 30), 20)):
        kw = {f"k{i + 1}": k for i, k in enumerate(ks) if k is not None}
        t = Test(f"axpbypcz_{name}_worked", "SimdLanes", ["uint8"] * 3, "uint16", "uint8", 1,
                 op="axpbypcz", **kw, d=d)
        terms = [np.uint16(v) * (np.uint16(1) if k is None else np.uint16(k)) for v, k in zip(x, ks)]
        r = ((terms[0] + terms[1] + terms[2]) // np.uint16(d)).astype(np.uint8)
        assert int(r) == want, r
        t.step(en(fire=1), [[v] for v in x], [want])
        out.append(t)
    for name, k, a, want in (("k128", 128, 128, 255), ("km32768", -32768, 255, 0)):
        t = Test(f"threshold_{name}_worked", "SimdLanes", ["uint8"], "int16", "uint8", 1,
                 op="threshold", k=k, hi=255)
        delta = np.int16(a) - np.int16(k) + np.int16(1)  # 255 + 32768 + 1 wraps to -32512
        r = (np.int16(255) * np.minimum(np.maximum(delta, np.int16(0)), np.int16(1))).astype(np.uint8)
        assert int(r) == want, r
        t.step(en(fire=1), [[a]], [want])
        out.append(t)
    return out


def options():
    """requant, axpbypcz and threshold at their types, lanes 1, 4 and 8, the slots at the
    type's ends (k at its min and max, lo = hi, d = 1 and the largest power of two it holds),
    random, and from their CSRs."""
    out = worked()
    lanes = iter([1, 4, 8] * 40)
    for t_a, t_op, t_out in (("int32", "int32", "int8"), ("int16", "int16", "int8"),
                             ("uint32", "uint32", "uint8")):
        info = np.iinfo(NP[t_op])
        lo, hi = int(info.min), int(info.max)
        v = int(rand(t_op, 1)[0])
        for tag, (d, l, h) in (("full", (1, lo, hi)), ("dmax", (d_max(t_op), lo, hi)),
                               ("lo_eq_hi", (4, v, v)), ("clamp", (1024, 0, 127)),
                               ("lo_above_hi", (2, hi, lo))):
            w = next(lanes)
            out.append(requant(f"requant_{t_a}_to_{t_out}_w{w}_{tag}", t_a, t_op, t_out, w, d, l,
                               h))
    for t_in, t_op, t_out in (("uint8", "uint16", "uint8"), ("int32", "int32", "int32"),
                              ("int32", "int32", "int8")):
        info = np.iinfo(NP[t_op])
        lo, hi = int(info.min), int(info.max)
        for tag, ks, d in (("kmin", (lo, lo, lo), 1), ("kmax", (hi, hi, hi), d_max(t_op)),
                           ("unset", (None, None, None), 4), ("mixed", (lo, None, hi), 256),
                           ("csr", ("csr", None, "csr"), 2), ("csr3", ("csr", "csr", "csr"), 1)):
            w = next(lanes)
            out.append(axpbypcz(f"axpbypcz_{t_in}_at_{t_op}_to_{t_out}_w{w}_{tag}", t_in, t_op,
                                t_out, w, ks, d))
    for t_a, t_op, t_out in (("uint8", "int16", "uint8"), ("uint16", "uint16", "uint16"),
                             ("int32", "int32", "int8")):
        info = np.iinfo(NP[t_op])
        lo, hi = int(info.min), int(info.max)
        for tag, k, h in (("kmin", lo, hi), ("kmax", hi, 1), ("k0", 0, hi),
                          ("krand", int(rand(t_op, 1)[0]), int(rand(t_op, 1)[0])),
                          ("kcsr", "csr", hi)):
            w = next(lanes)
            out.append(threshold(f"threshold_{t_a}_at_{t_op}_to_{t_out}_w{w}_{tag}", t_a, t_op,
                                 t_out, w, k, h))
    return out


def fold(op, acc, x, t_out):
    """A fold's step at t_out: acc + x, wrapping, or max(acc, x)."""
    return np.maximum(acc, x) if op == "max" else wrap(acc + x, t_out)


def lanes_fold(op, a, t_out):
    """A beat's lanes, each cast to t_out, through the tree at t_out: their sum or max."""
    x = a.astype(NP[t_out])
    return x.max() if op == "max" else x.sum(dtype=NP[t_out])


def tree(name, t_in, t_out, lanes, beats, firings=10, op="add"):
    t = Test(name, "TreeAccumulate", [t_in], t_out, t_out, lanes, op=op)
    acc, d = NP[t_out](0), 0
    for k in range(firings):
        fire = RNG.random() < 0.8
        a = rand(t_in, lanes)
        first = d == 0
        t.step(en(fire=fire, first=first), [a], acc)
        if fire:
            x = lanes_fold(op, a, t_out)
            acc = x if first else fold(op, acc, x, t_out)
            d = (d + 1) % beats
    return t


def mac(name, t_in, op_t, out_t, lanes, beats, firings=12):
    t = Test(name, "Mac", [t_in, t_in], op_t, out_t, lanes, accumulate=True, regOut=False)
    s, d = np.zeros(lanes, NP[out_t]), 0
    for _ in range(firings):
        fire = RNG.random() < 0.8
        a, b = rand(t_in, lanes), rand(t_in, lanes)
        first = d == 0
        t.step(en(fire=fire, first=first), [a, b], s)
        if fire:
            p = (a.astype(NP[op_t]) * b.astype(NP[op_t])).astype(NP[out_t])
            s = p if first else wrap(s + p, out_t)
            d = (d + 1) % beats
    return t


def mac_plain(name, t_in, op_t, out_t, lanes, reg_out, steps=6):
    t = Test(name, "Mac", [t_in, t_in, out_t], op_t, out_t, lanes, accumulate=False,
             regOut=reg_out)
    r = np.zeros(lanes, NP[out_t])
    for _ in range(steps):
        e = RNG.random() < 0.7
        a, b, c = rand(t_in, lanes), rand(t_in, lanes), rand(out_t, lanes)
        y = wrap((a.astype(NP[op_t]) * b.astype(NP[op_t])).astype(NP[out_t]) + c, out_t)
        t.step(en(e=e), [a, b, c], r if reg_out else y)
        if reg_out and e:
            r = y
    return t


def mac_seed(name, t_in, out_t, lanes, beats, firings=12):
    """A seeded Mac (accumulate) at out_t: its third input the seed, its output's lanes,
    a random one each step; a job's first firing starts from it, s <- seed + a * b."""
    t = Test(name, "Mac", [t_in, t_in, out_t], out_t, out_t, lanes, accumulate=True,
             regOut=False, seed=True)
    s, d = np.zeros(lanes, NP[out_t]), 0
    for _ in range(firings):
        fire = RNG.random() < 0.8
        a, b, q = rand(t_in, lanes), rand(t_in, lanes), rand(out_t, lanes)
        first = d == 0
        t.step(en(fire=fire, first=first), [a, b, q], s)
        if fire:
            p = a.astype(NP[out_t]) * b.astype(NP[out_t])
            s = wrap((q if first else s) + p, out_t)
            d = (d + 1) % beats
    return t


def mac_bank(name, t_in, out_t, lanes, rows, beats, firings=24, seed=False):
    """A Mac with a bank of rows R at out_t: firing f adds a * b into row f mod R, its
    job's first R firings starting their rows (first); the output is the row the last firing
    wrote (drain, the RTL's pin). T = beats firings a job, a multiple of R. Seeded, its
    third input the seed, a random one each step: a row's first firing starts from it."""
    t = Test(name, "Mac", [t_in, t_in] + [out_t] * seed, out_t, out_t, lanes, accumulate=True,
             regOut=False, rows=rows, **({"seed": True} if seed else {}))
    bank, last, d = np.zeros((rows, lanes), NP[out_t]), 0, 0
    for _ in range(firings):
        fire = RNG.random() < 0.8
        a, b = rand(t_in, lanes), rand(t_in, lanes)
        q = rand(out_t, lanes) if seed else None
        row, first = d % rows, d < rows
        t.step(en(fire=fire, first=first), [a, b] + [q] * seed, bank[last], row, last)
        if fire:
            p = a.astype(NP[out_t]) * b.astype(NP[out_t])
            start = q if seed else 0
            bank[row] = wrap(start + p if first else bank[row] + p, out_t)
            last, d = row, (d + 1) % beats
    return t


def serial(name, t_in, t_out, lanes, beats, words=4, op="add"):
    t = Test(name, "SerialAccumulate", [t_in], t_out, t_out, lanes,
             **({} if op == "add" else {"op": op}))
    acc, d = NP[t_out](0), 0
    for _ in range(words):
        a = rand(t_in, lanes)
        first = d == 0
        for lane in range(lanes):
            read = True
            t.step(en(read=read, first=first, lane=lane), [a], acc)
            x = a[lane].astype(NP[t_out])
            acc = x if (first and lane == 0) else fold(op, acc, x, t_out)
        d = (d + 1) % beats
    t.step(EN0, [rand(t_in, lanes)], acc)
    return t


def tree_seed(name, t_in, t_out, lanes, beats, firings=10, op="add"):
    """A seeded TreeAccumulate: its second input the seed, one element; a job's first
    firing starts from it, acc <- op(seed, tree(a))."""
    t = Test(name, "TreeAccumulate", [t_in, t_out], t_out, t_out, lanes, op=op, seed=True)
    acc, d = NP[t_out](0), 0
    for _ in range(firings):
        fire = RNG.random() < 0.8
        a, q = rand(t_in, lanes), rand(t_out, 1)
        first = d == 0
        t.step(en(fire=fire, first=first), [a, q], acc)
        if fire:
            x = lanes_fold(op, a, t_out)
            acc = fold(op, q[0], x, t_out) if first else fold(op, acc, x, t_out)
            d = (d + 1) % beats
    return t


def serial_seed(name, t_in, t_out, lanes, beats, words=4, op="add"):
    """A seeded SerialAccumulate: lane by lane as unseeded, and the job's first beat's firing
    (its last lane, fire) folds the seed in."""
    t = Test(name, "SerialAccumulate", [t_in, t_out], t_out, t_out, lanes, seed=True,
             **({} if op == "add" else {"op": op}))
    acc, d = NP[t_out](0), 0
    for _ in range(words):
        a, q = rand(t_in, lanes), rand(t_out, 1)
        first = d == 0
        for lane in range(lanes):
            fire = lane == lanes - 1
            t.step(en(fire=fire, read=1, first=first, lane=lane), [a, q], acc)
            x = a[lane].astype(NP[t_out])
            acc = x if (first and lane == 0) else fold(op, acc, x, t_out)
            if first and fire:
                acc = fold(op, acc, q[0], t_out)
        d = (d + 1) % beats
    t.step(EN0, [rand(t_in, lanes), rand(t_out, 1)], acc)
    return t


def lane_acc(name, t_in, t_out, lanes, beats, firings=12):
    """LaneAccumulate: per lane s <- first ? a : s + a at t_out, a job every `beats` fires."""
    t = Test(name, "LaneAccumulate", [t_in], t_out, t_out, lanes)
    s, d = np.zeros(lanes, NP[t_out]), 0
    for _ in range(firings):
        fire = RNG.random() < 0.8
        a = rand(t_in, lanes)
        first = d == 0
        t.step(en(fire=fire, first=first), [a], s)
        if fire:
            x = a.astype(NP[t_out])
            s = x if first else wrap(s + x, t_out)
            d = (d + 1) % beats
    return t


def buffer(name, dtype, lanes, depth, steps=12):
    t = Test(name, "LinkBuffer", [dtype], dtype, dtype, lanes, depth=depth)
    slots = [np.zeros(lanes, NP[dtype]) for _ in range(depth)]
    w = r = occ = 0
    for _ in range(steps):
        take = occ > 0 and RNG.random() < 0.6
        load = (occ < depth or take) and RNG.random() < 0.7
        a = rand(dtype, lanes)
        t.step(en(load=load, ws=w, rs=r), [a], slots[r])
        if load:
            slots[w] = a
            w = (w + 1) % depth
        if take:
            r = (r + 1) % depth
        occ += int(load) - int(take)
    return t


class Halo:
    """A halo link as snax-forge's DECISIONS states it: H = ceil((T - 1) / W) beats held, oldest first; tap t,
    lane l is element l + t of the held beats' elements then the incoming beat's; on load the
    held beats shift by one, the incoming beat the newest."""

    def __init__(self, dtype, lanes, taps):
        self.lanes, self.taps = lanes, taps
        self.held = [np.zeros(lanes, NP[dtype]) for _ in range(-(-(taps - 1) // lanes))]

    def out(self, beat):
        e = np.concatenate(self.held + [beat])
        return np.concatenate([e[t:t + self.lanes] for t in range(self.taps)])

    def load(self, beat):
        self.held = self.held[1:] + [np.asarray(beat)]


def halo(name, dtype, lanes, taps, steps=12, p_load=0.7):
    """A HaloLink on random beats and loads: its taps, tap by tap, every step."""
    t = Test(name, "HaloLink", [dtype], dtype, dtype, lanes, taps=taps)
    m = Halo(dtype, lanes, taps)
    for _ in range(steps):
        a = rand(dtype, lanes)
        load = bool(RNG.random() < p_load)
        t.step(en(load=load), [a], m.out(a))
        if load:
            m.load(a)
    return t


def halo_worked():
    """The halo link's worked examples, a load every beat: from beat H + 1 on, each beat in gives one
    output, so a job gives beats in - H; the steps before give the fill's taps (zeros held)."""
    out = []
    for lanes, taps, beats, want in (
            (4, 3, [[1, 2, 3, 4], [5, 6, 7, 8], [9, 10, 11, 12]],
             [[1, 2, 3, 4, 2, 3, 4, 5, 3, 4, 5, 6], [5, 6, 7, 8, 6, 7, 8, 9, 7, 8, 9, 10]]),
            (1, 3, [[1], [2], [3], [4]], [[1, 2, 3], [2, 3, 4]]),
            (2, 5, [[1, 2], [3, 4], [5, 6], [7, 8]],
             [[1, 2, 2, 3, 3, 4, 4, 5, 5, 6], [3, 4, 4, 5, 5, 6, 6, 7, 7, 8]])):
        t = Test(f"halo_worked_w{lanes}_t{taps}", "HaloLink", ["uint8"], "uint8", "uint8", lanes,
                 taps=taps)
        m = Halo("uint8", lanes, taps)
        h = len(m.held)
        assert len(beats) - h == len(want)
        for i, b in enumerate(beats):
            got = m.out(np.array(b, np.uint8))
            if i >= h:
                assert got.tolist() == want[i - h], (lanes, taps, i, got)
            t.step(en(load=1), [b], got)
            m.load(np.array(b, np.uint8))
        out.append(t)
    # W 8, T 3: tap t is bits [8 t, 8 t + 64) of {incoming, held} as 128 bits, held low
    t = Test("halo_worked_w8_t3_bits", "HaloLink", ["uint8"], "uint8", "uint8", 8, taps=3)
    m, held = Halo("uint8", 8, 3), 0
    for _ in range(6):
        a = rand("uint8", 8)
        word = int.from_bytes(a.tobytes(), "little") << 64 | held
        got = m.out(a)
        for k in range(3):
            assert int.from_bytes(got[8 * k:8 * k + 8].tobytes(), "little") == \
                (word >> (8 * k)) & ((1 << 64) - 1)
        t.step(en(load=1), [a], got)
        m.load(a)
        held = int.from_bytes(a.tobytes(), "little")
    out.append(t)
    return out


def halos():
    """The worked examples; T 2, 3 and 5 at W 1, 2, 4, 8 and 32 on uint8 and at W 4 on int32,
    random beats and loads; and 200 beats at W 8, T 3, uint8, a load in most (the cross-check
    with snax-forge's model)."""
    out = halo_worked()
    for taps in (2, 3, 5):
        for lanes in (1, 2, 4, 8, 32):
            out.append(halo(f"halo_uint8_w{lanes}_t{taps}", "uint8", lanes, taps))
        out.append(halo(f"halo_int32_w4_t{taps}", "int32", 4, taps))
    out.append(halo("halo_uint8_w8_t3_200", "uint8", 8, 3, steps=200, p_load=0.85))
    return out


def fixed():
    """The named vectors, worked by hand and checked against NumPy here."""
    out = []
    # Plain W = 4: y = a * b + c
    t = Test("mac_plain_w4", "Mac", ["int64"] * 3, "int64", "int64", 4, accumulate=False,
             regOut=False)
    t.step(EN0, [[3, 5, -9, 5], [-1, 0, 2, -4], [8, -9, -4, -3]], [5, -9, -22, -23])
    out.append(t)
    # Accumulate W = 2, J = 2, T = 3: A's rows against p, lane by lane
    t = Test("mac_acc_w2_j2_t3", "Mac", ["int64"] * 2, "int64", "int64", 2, accumulate=True,
             regOut=False)
    rows, p = [[1, -2, 3, 4, -5, 6], [2] * 6], [2, 1, 0, -1, 3, 2]
    s = [0, 0]
    for j, row in enumerate(rows):
        for k in range(3):
            a, b = row[2 * k:2 * k + 2], p[2 * k:2 * k + 2]
            t.step(en(fire=1, first=k == 0), [a, b], s)
            prod = [x * y for x, y in zip(a, b)]
            s = prod if k == 0 else [x + y for x, y in zip(s, prod)]
        assert s == [[-13, 6], [10, 4]][j]
    t.step(EN0, [[0, 0], [0, 0]], [10, 4])
    out.append(t)
    # The int32 product that wraps, W = 2, T = 8: q = (-2147478991, 4)
    t = Test("mac_int32_wrap_w2_t8", "Mac", ["int32"] * 2, "int32", "int32", 2, accumulate=True,
             regOut=False)
    a = [[46341, 1]] + [[3, 1]] * 3 + [[3, 0]] * 3 + [[6, 0]]
    b = [[46341, 1]] + [[1, 1]] * 6 + [[1, 0]]
    s = np.zeros(2, np.int32)
    for k in range(8):
        t.step(en(fire=1, first=k == 0), [a[k], b[k]], s)
        prod = (np.array(a[k], np.int32) * np.array(b[k], np.int32)).astype(np.int32)
        s = prod if k == 0 else (s + prod).astype(np.int32)
    assert s.tolist() == [-2147478991, 4], s
    t.step(EN0, [[0, 0], [0, 0]], s)
    out.append(t)
    # SerialAccumulate over (-13, 6): -13, then -7
    t = Test("serial_partials", "SerialAccumulate", ["int64"], "int64", "int64", 2)
    t.step(en(read=1, first=1, lane=0), [[-13, 6]], [0])
    t.step(en(read=1, first=1, lane=1), [[-13, 6]], [-13])
    t.step(EN0, [[0, 0]], [-7])
    out.append(t)
    # LaneAccumulate, rowsum 2's worked example: W = 2, J = 2, T = 3, a column a beat; A's rows
    # (1, 2, 3), (4, 5, 6) give 6, 15, then (7, 8, 9), (10, 11, 12) give 24, 33
    t = Test("lane_acc_rowsum_w2_j2_t3", "LaneAccumulate", ["int64"], "int64", "int64", 2)
    a = np.arange(1, 13).reshape(4, 3)
    s = [0, 0]
    for j in range(2):
        for k in range(3):
            col = a[2 * j:2 * j + 2, k].tolist()
            t.step(en(fire=1, first=k == 0), [col], s)
            s = col if k == 0 else [x + y for x, y in zip(s, col)]
        assert s == [[6, 15], [24, 33]][j], s
    t.step(EN0, [[0, 0]], s)
    out.append(t)
    return out


# The encoder's blocks: SimdLanes at iexp, recip, qmul and rqadd (d, lo and hi baked or from their
# CSRs, requant's too), pipelined over stages, and the folds at max


def pipelined(t, rows, stages):
    """Steps of a SimdLanes of `stages` registers: rows, per step (inputs, its lanes' result, sets
    before it), each result seen `stages` advances later (adv, the step's en, at random; 0 from
    reset); at stages 0 the result in its own step."""
    regs = [None] * stages
    for ins, r, sets in rows:
        t.lines += [f"set {k} {v}" for k, v in sets]
        adv = stages > 0 and RNG.random() < 0.7
        out = r if stages == 0 else (np.zeros(t.lanes, np.int64) if regs[-1] is None else regs[-1])
        t.step(en(fire=1, e=adv), ins, out)
        if adv:
            regs = [r] + regs[:-1]
    return t


def iexp_lanes(a, b, t_op, k1, k2, k3):
    """iexp at t_op, NumPy's, as snax-forge's brm/function.py writes it: g = b - a, z = g // k1,
    p = -g + k1 z + k2, (p p + k3) >> z, 0 at z >= the width, unshifted at z < 0."""
    T = NP[t_op]
    gap = b.astype(T) - a.astype(T)
    z = gap // T(k1)
    p = -gap + T(k1) * z + T(k2)
    v = p * p + T(k3)
    width = np.dtype(T).itemsize * 8
    return np.where(z >= width, 0, v >> np.clip(z, 0, width - 1)).astype(T)


def scores(lanes):
    """The encoder's iexp inputs: a row max b (int8) and scores a <= b, a fifth anywhere (a > b,
    outside the op's domain), a quarter of the maxima at int8's ends."""
    b = rand_edges("int8", lanes)
    below = np.array([RNG.integers(-128, int(x), endpoint=True) for x in b], np.int8)
    return np.where(RNG.random(lanes) < 0.2, rand("int8", lanes), below).astype(np.int8), b


def iexp(name, t_a, t_op, t_out, lanes, k1, k2, k3, steps=8, stages=0, enc=False):
    kw = {"op": "iexp", "k1": k1, "k2": k2, "k3": k3} | ({"stages": stages} if stages else {})
    t = Test(name, "SimdLanes", [t_a, t_a], t_op, t_out, lanes, **kw)
    rows = []
    for _ in range(steps):
        a, b = scores(lanes) if enc else (rand_edges(t_a, lanes), rand_edges(t_a, lanes))
        rows.append(([a, b], wrap(iexp_lanes(a, b, t_op, k1, k2, k3), t_out), []))
    return pipelined(t, rows, stages)


def recip(name, t_a, t_op, t_out, lanes, k, stages=0, steps=10, near=False):
    """k // a at t_op, NumPy's floor (0 at a = 0); k baked or "csr", set once (a busy group holds
    it: recip reads it in every stage); a among the encoder's sums (686 ... 21952) when near."""
    T = NP[t_op]
    kw = {"op": "recip"} | ({} if k == "csr" else {"k": k}) | ({"stages": stages} if stages else {})
    t = Test(name, "SimdLanes", [t_a], t_op, t_out, lanes, **kw)
    if k == "csr":
        t.lines.append("kcsr")
        kv, sets = int(rand_edges(t_op, 1)[0]), None
        sets = [("k", kv)]
    else:
        kv, sets = k, []
    rows = []
    for i in range(steps):
        a = rand_edges(t_a, lanes)
        if near:
            a = np.where(RNG.random(lanes) < 0.5, RNG.integers(686, 21952, lanes, endpoint=True),
                         a).astype(NP[t_a])
        with np.errstate(divide="ignore", over="ignore"):
            r = T(kv) // a.astype(T)
        rows.append(([a], wrap(r, t_out), sets if i == 0 else []))
    return pipelined(t, rows, stages)


def clamp_op(name, op, ins, t_op, t_out, lanes, d, lo, hi, steps=8, stages=0, near=False):
    """requant (one input), qmul or rqadd (two) at t_op: min(max(q, lo), hi), q = a // d,
    a * b // d or a // d + b; d, lo and hi each an int (baked) or "csr" (set anew before every
    other step, d a power of two up to the largest t_op holds); operands of int32 among the
    encoder's (0 ... 2^24) half the time when near."""
    T = NP[t_op]
    slots = {"d": d, "lo": lo, "hi": hi}
    kw = {"op": op, **slots} | ({"stages": stages} if stages else {})
    t = Test(name, "SimdLanes", ins, t_op, t_out, lanes, **kw)
    now = {k: v for k, v in slots.items() if v != "csr"}
    rows = []
    for i in range(steps):
        sets = []
        for k, v in slots.items():
            if v == "csr" and i % 2 == 0:
                now[k] = (1 << int(RNG.integers(0, d_max(t_op).bit_length() - 1, endpoint=True))
                          if k == "d" else int(rand_edges(t_op, 1)[0]))
                sets.append((k, now[k]))
        xs = [rand_edges(x, lanes) for x in ins]
        if near:
            xs = [np.where((RNG.random(lanes) < 0.5) & (x == "int32"),
                           RNG.integers(0, 1 << 24, lanes, endpoint=True), v).astype(NP[x])
                  for v, x in zip(xs, ins)]
        v = [x.astype(T) for x in xs]
        q = (v[0] // T(now["d"]) if op == "requant" else v[0] * v[1] // T(now["d"])
             if op == "qmul" else v[0] // T(now["d"]) + v[1])
        rows.append((xs, wrap(np.minimum(np.maximum(q, T(now["lo"])), T(now["hi"])), t_out),
                     sets))
    return pipelined(t, rows, stages)


def simd_stages(name, op, t_a, t_b, t_out, lanes, stages, steps=12):
    """A two-stream SimdLanes at op over stages registers."""
    T = np.result_type(NP[t_a], NP[t_b])
    t = Test(name, "SimdLanes", [t_a, t_b], T.name, t_out, lanes, op=op, stages=stages)
    rows = []
    for _ in range(steps):
        a, b = rand_edges(t_a, lanes), rand_edges(t_b, lanes)
        x, y = a.astype(T), b.astype(T)
        r = {"add": x + y, "sub": x - y, "mul": x * y, "min": np.minimum(x, y),
             "max": np.maximum(x, y)}[op]
        rows.append(([a, b], wrap(r, t_out), []))
    return pipelined(t, rows, stages)


def tree_max(name, t_in, t_out, lanes, beats, seed=False, firings=12):
    """TreeAccumulate at max: acc <- first ? max(lanes) : max(acc, max(lanes)), the lanes cast
    to t_out, compared by its signedness; seeded, the first from max(seed, max(lanes))."""
    t = Test(name, "TreeAccumulate", [t_in] + ([t_out] if seed else []), t_out, t_out, lanes,
             op="max", **({"seed": True} if seed else {}))
    acc, d = NP[t_out](0), 0
    for _ in range(firings):
        fire = RNG.random() < 0.8
        a, q = rand_edges(t_in, lanes), rand_edges(t_out, 1)
        first = d == 0
        t.step(en(fire=fire, first=first), [a] + ([q] if seed else []), acc)
        if fire:
            x = a.astype(NP[t_out]).max()
            acc = (max(q[0], x) if seed else x) if first else max(acc, x)
            d = (d + 1) % beats
    t.step(EN0, [rand(t_in, lanes)] + ([rand(t_out, 1)] if seed else []), acc)
    return t


def serial_max(name, t_in, t_out, lanes, beats, seed=False, words=4):
    """SerialAccumulate at max, lane by lane; seeded, the job's first beat's firing (its last
    lane) takes the seed's max too."""
    t = Test(name, "SerialAccumulate", [t_in] + ([t_out] if seed else []), t_out, t_out, lanes,
             op="max", **({"seed": True} if seed else {}))
    acc, d = NP[t_out](0), 0
    for _ in range(words):
        a, q = rand_edges(t_in, lanes), rand_edges(t_out, 1)
        first = d == 0
        for lane in range(lanes):
            fire = lane == lanes - 1
            t.step(en(fire=fire, read=1, first=first, lane=lane), [a] + ([q] if seed else []), acc)
            x = a[lane].astype(NP[t_out])
            acc = x if (first and lane == 0) else max(acc, x)
            if seed and first and fire:
                acc = max(acc, q[0])
        d = (d + 1) % beats
    t.step(EN0, [rand(t_in, lanes)] + ([rand(t_out, 1)] if seed else []), acc)
    return t


def encoder_worked():
    """The encoder's worked lanes, each checked against NumPy here: iexp at a = b gives 686, at
    b - a = 11 (21^2 + 245) >> 1 = 343, at 5 16^2 + 245 = 501; recip 2^23 // 1027 = 8168; qmul (16490, 8168) at d 2^23
    gives 16."""
    out = []
    a, b = np.array([5, -6, -128, 0], np.int8), np.array([5, 5, -128, 5], np.int8)
    r = iexp_lanes(a, b, "int32", 11, 21, 245).astype(np.int16)
    assert r.tolist() == [686, 343, 686, 501], r  # b - a = 5: z 0, p 16, 256 + 245
    t = Test("iexp_worked_w4", "SimdLanes", ["int8", "int8"], "int32", "int16", 4, op="iexp", k1=11,
             k2=21, k3=245)
    t.step(en(fire=1), [a, b], r)
    out.append(t)
    r = np.int32(1 << 23) // np.array([1027, 686], np.int32)
    assert r.tolist() == [8168, 12228], r
    t = Test("recip_worked_w2", "SimdLanes", ["int32"], "int32", "int32", 2, op="recip", k=1 << 23)
    t.step(en(fire=1), [[1027, 686]], r)
    out.append(t)
    r = np.minimum(np.maximum(np.int32(16490) * np.int32(8168) // np.int32(1 << 23),
                              np.int32(-128)), np.int32(127)).astype(np.int8)
    assert int(r) == 16, r
    t = Test("qmul_worked_w1", "SimdLanes", ["int32", "int32"], "int32", "int8", 1, op="qmul",
             d=1 << 23, lo=-128, hi=127)
    t.step(en(fire=1), [[16490], [8168]], [16])
    out.append(t)
    return out


def encoder():
    """iexp over the encoder's scores (int8 at int32 into int16, k 11, 21, 245) at 1, 4 and 8
    lanes and at other types and constants; recip at int32 (k 2^23, random, from its CSR) at
    stages 0, 1, 4 and 8, at int8 and uint16; qmul and rqadd at the encoder's types (qmul d 2^23
    into int8, rqadd an int8 b at d 256 or 1024) and others, requant too, d, lo and hi baked and
    from their CSRs; plain ops over 1 to 5 stages; the folds at max, seeded and not, int8 into
    int8, int32 into int32 and wider."""
    out = encoder_worked()
    for w in (1, 4, 8):
        out.append(iexp(f"iexp_enc_w{w}", "int8", "int32", "int16", w, 11, 21, 245, enc=True))
    out.append(iexp("iexp_enc_w4_s3", "int8", "int32", "int16", 4, 11, 21, 245, stages=3,
                    enc=True))
    for t_a, t_op, t_out, k1, k2, k3 in (("int16", "int32", "int32", 3, -7, 100),
                                         ("uint8", "uint16", "uint16", 1, 200, 17),
                                         ("int8", "int64", "int32", 50, 21, 245)):
        out.append(iexp(f"iexp_{t_a}_at_{t_op}_k{k1}", t_a, t_op, t_out, 4, k1, k2, k3))
    for stages in (0, 1, 4, 8):
        for tag, k in (("k2p23", 1 << 23), ("krand", int(rand("int32", 1)[0])), ("kcsr", "csr")):
            out.append(recip(f"recip_int32_{tag}_s{stages}", "int32", "int32", "int32", 4, k,
                             stages, near=tag == "k2p23"))
    for t_a, t_op, t_out, stages in (("int8", "int8", "int8", 2), ("int8", "int8", "int8", 8),
                                     ("uint16", "uint16", "uint16", 4),
                                     ("int16", "int32", "int16", 1)):
        out.append(recip(f"recip_{t_a}_at_{t_op}_s{stages}", t_a, t_op, t_out, 4, "csr", stages))
    for op, ins, t_op, t_out, d, lo, hi, near in (
            ("qmul", ["int32", "int32"], "int32", "int8", 1 << 23, -128, 127, True),
            ("rqadd", ["int32", "int8"], "int32", "int8", 256, -128, 127, True),
            ("rqadd", ["int32", "int8"], "int32", "int8", 1024, -128, 127, True),
            ("requant", ["int32"], "int32", "int8", 1024, 0, 127, True),
            ("qmul", ["int16", "int16"], "int32", "int16", 4, -1000, 1000, False),
            ("rqadd", ["uint16", "uint8"], "uint16", "uint8", 8, 0, 255, False)):
        tag = f"{op}_{'x'.join(ins)}_to_{t_out}_d{d}"
        for w, slots in ((4, (d, lo, hi)), (8, ("csr", "csr", "csr")), (1, (d, "csr", hi))):
            pins = "".join("r" if v == "csr" else "b" for v in slots)
            out.append(clamp_op(f"{tag}_w{w}_{pins}", op, ins, t_op, t_out, w, *slots,
                                near=near))
    out.append(clamp_op("qmul_int32_w2_rrr_s2", "qmul", ["int32", "int32"], "int32", "int8", 2,
                        "csr", "csr", "csr", stages=2))
    for op, t_a, t_b, w, stages in (("add", "int32", "int32", 4, 1), ("mul", "int8", "int16", 8, 3),
                                    ("max", "uint16", "uint16", 4, 5), ("sub", "int64", "int64", 2, 2)):
        out.append(simd_stages(f"simd_{op}_{t_a}x{t_b}_w{w}_s{stages}", op, t_a, t_b,
                               np.result_type(NP[t_a], NP[t_b]).name, w, stages))
    for t_in, t_out, w in (("int8", "int8", 8), ("int32", "int32", 2), ("int8", "int32", 8),
                           ("uint16", "uint32", 4), ("int64", "int64", 1)):
        for seed in (False, True):
            tag = f"{t_in}_to_{t_out}_w{w}" + ("_seed" if seed else "")
            out.append(tree_max(f"tree_max_edges_{tag}", t_in, t_out, w, 3, seed=seed))
            out.append(serial_max(f"serial_max_edges_{tag}", t_in, t_out, w, 2, seed=seed))
    return out

# =============================================================================
# A cross-check, written apart from the tests above for the same ops (another round's
# encoder(), its vectors as it wrote them): iexp, recip, qmul, rqadd, the folds' max, a
# pipeline whose step gives advance
# =============================================================================


def iexp_ref(a, b, t_op, k1, k2, k3):
    """iexp at t_op as snax-forge's simd: gap = b - a, z = gap // k1, p = -gap + k1 z + k2,
    (p p + k3) >> z; 0 where z reaches t_op's width, no shift where z < 0."""
    T = NP[t_op]
    gap = b.astype(T) - a.astype(T)
    z = gap // T(k1)
    p = -gap + T(k1) * z + T(k2)
    v = p * p + T(k3)
    width = np.iinfo(T).bits
    return np.where(z >= width, T(0), v >> np.clip(z, 0, width - 1).astype(T)).astype(T)


def piped(t, stages, comb, values, fire=1):
    """One step of a SimdLanes of stages registers (the pipeline's model, regs oldest last):
    the output is the last register (comb at 0 stages); advance, random but on a firing,
    moves them. Returns nothing; t.regs keeps the registers."""
    if stages == 0:
        t.step(en(fire=fire), values, comb)
        return
    advance = bool(fire) or RNG.random() < 0.6
    t.step(en(fire=fire), values, t.regs[-1], advance=advance)
    if advance:
        t.regs = [comb] + t.regs[:-1]


def iexp_piped(name, t_a, t_b, t_op, t_out, lanes, ks, below=True, steps=8, stages=0):
    """SimdLanes at iexp, k1, k2, k3 baked; below: b at or above a (b a row's max, iexp's
    domain), else any b."""
    t = Test(name, "SimdLanes", [t_a, t_b], t_op, t_out, lanes, op="iexp", k1=ks[0], k2=ks[1],
             k3=ks[2], **({"stages": stages} if stages else {}))
    t.regs = [np.zeros(lanes, NP[t_out])] * stages
    for _ in range(steps):
        a, b = rand_edges(t_a, lanes), rand_edges(t_b, lanes)
        if below:
            b = np.maximum(b.astype(NP[t_op]), a.astype(NP[t_op])).astype(NP[t_b])
            b[0] = a[0]  # t = 0: the row's max itself
        piped(t, stages, wrap(iexp_ref(a, b, t_op, *ks), t_out), [a, b])
    return t


def recip_piped(name, t_a, t_op, t_out, lanes, k, stages, steps=10, a_range=None):
    """SimdLanes at recip: k // a at t_op, NumPy's floor division (0 where a is 0), k an int
    (baked) or "csr" (a random value set before every third step, the pipeline drained first:
    stages advances of a = 0, which give 0 whatever k the divider reads, as a busy group holds
    its CSR writes until its pipeline is empty); stages registers; a over its type, or in
    a_range (the encoder's row sums)."""
    T = NP[t_op]
    t = Test(name, "SimdLanes", [t_a], t_op, t_out, lanes, op="recip",
             **({} if k == "csr" else {"k": k}), **({"stages": stages} if stages else {}))
    if k == "csr":
        t.lines.append("kcsr")
    t.regs = [np.zeros(lanes, NP[t_out])] * stages
    kv = k
    for i in range(steps):
        if k == "csr" and i % 3 == 0:
            for _ in range(stages if i else 0):  # empty: no draw, so the tests after stay
                zero = np.zeros(lanes, NP[t_a])
                t.step(en(fire=0), [zero], t.regs[-1], advance=1)
                t.regs = [np.zeros(lanes, NP[t_out])] + t.regs[:-1]
            kv = int(rand_edges(t_op, 1)[0])
            t.lines.append(f"set k {kv}")
        a = (rand_edges(t_a, lanes) if a_range is None
             else RNG.integers(*a_range, lanes).astype(NP[t_a]))
        fire = int(RNG.random() < 0.8)
        piped(t, stages, wrap(T(kv) // a.astype(T), t_out), [a], fire)
    for _ in range(stages + 1):  # drain the pipeline: no firing, the lanes still compute
        a = rand_edges(t_a, lanes)
        piped(t, stages, wrap(T(kv) // a.astype(T), t_out), [a], 0)
    return t


def pair(name, op, t_a, t_b, t_op, t_out, lanes, d, lo, hi, steps=8, small=False):
    """SimdLanes at qmul (min(max(a * b // d, lo), hi)) or rqadd (min(max(a // d + b, lo),
    hi)) at t_op, wrapping; d, lo and hi each an int (baked) or "csr" (a random value set
    before every other step; d a power of two); small: a and b within the encoder's ranges
    (|a| < 2^16, 0 <= b < 2^14), else over their types."""
    T = NP[t_op]
    kw = {s: v for s, v in (("d", d), ("lo", lo), ("hi", hi))}
    t = Test(name, "SimdLanes", [t_a, t_b], t_op, t_out, lanes, op=op, **kw)
    now = dict(kw)
    for i in range(steps):
        for s, v in kw.items():
            if v == "csr" and i % 2 == 0:
                info = np.iinfo(T)
                now[s] = (1 << int(RNG.integers(0, info.bits - (1 if info.min < 0 else 0)))
                          if s == "d" else int(rand_edges(t_op, 1)[0]))
                t.lines.append(f"set {s} {now[s]}")
        if small:
            a = RNG.integers(-(2**16), 2**16, lanes).astype(NP[t_a])
            b = RNG.integers(0, 2**14, lanes).astype(NP[t_b])
        else:
            a, b = rand_edges(t_a, lanes), rand_edges(t_b, lanes)
        x, y = a.astype(T), b.astype(T)
        q = x * y // T(now["d"]) if op == "qmul" else x // T(now["d"]) + y
        t.step(en(fire=1), [a, b], wrap(np.minimum(np.maximum(q, T(now["lo"])), T(now["hi"])),
                                        t_out))
    return t


def requant_csr(name, t_a, t_op, t_out, lanes, steps=8, stages=0):
    """requant with d, lo and hi from their CSRs (d a power of two), set before every other
    step; stages registers."""
    T = NP[t_op]
    info = np.iinfo(T)
    t = Test(name, "SimdLanes", [t_a], t_op, t_out, lanes, op="requant", d="csr", lo="csr",
             hi="csr", **({"stages": stages} if stages else {}))
    t.regs = [np.zeros(lanes, NP[t_out])] * stages
    now = {}
    for i in range(steps):
        if i % 2 == 0:
            now = {"d": 1 << int(RNG.integers(0, info.bits - 1)),
                   "lo": int(RNG.integers(-128, 1)), "hi": int(RNG.integers(0, 128))}
            t.lines += [f"set {s} {v}" for s, v in now.items()]
        a = rand_edges(t_a, lanes)
        r = np.minimum(np.maximum(a.astype(T) // T(now["d"]), T(now["lo"])), T(now["hi"]))
        piped(t, stages, wrap(r, t_out), [a])
    return t


def cross_worked():
    """The encoder's worked lanes, each checked against NumPy here: iexp of a = b gives 686, of
    t = 11 gives 343; 2^23 // 1027 = 8168; qmul (16490, 8168) at d 2^23 gives 16."""
    out = []
    t = Test("iexp_worked", "SimdLanes", ["int8", "int8"], "int32", "int16", 2, op="iexp",
             k1=11, k2=21, k3=245)
    a, b = np.array([16, 37], np.int8), np.array([16, 48], np.int8)
    r = iexp_ref(a, b, "int32", 11, 21, 245).astype(np.int16)
    assert r.tolist() == [686, 343], r
    t.step(en(fire=1), [a, b], r)
    out.append(t)
    t = Test("recip_worked", "SimdLanes", ["int32"], "int32", "int32", 1, op="recip", k=2**23,
             stages=4)
    want = [2**23 // c for c in (686, 1027, 21952)]
    assert want[1] == 8168
    ins, regs = [686, 1027, 21952, 0, 0, 0, 0], [0] * 4
    for i, c in enumerate(ins):
        t.step(en(fire=int(i < 3)), [[c]], [regs[-1]], advance=1)
        regs = [2**23 // c if c else 0] + regs[:-1]
    assert regs[-1] == 0 and [want[0], want[1], want[2]] == [12228, 8168, 382]
    out.append(t)
    t = Test("qmul_worked", "SimdLanes", ["int32", "int32"], "int32", "int8", 1, op="qmul",
             d=2**23, lo=-128, hi=127)
    r = np.minimum(np.maximum(np.int32(16490) * np.int32(8168) // np.int32(2**23), -128), 127)
    assert int(r) == 16, r
    t.step(en(fire=1), [[16490], [8168]], [16])
    out.append(t)
    return out


def cross():
    """iexp, recip, qmul, rqadd, requant from CSRs, a pipelined SimdLanes, and the folds' max,
    at the encoder's types and around them."""
    out = cross_worked()
    ks = (11, 21, 245)
    for lanes in (8, 16):
        out.append(iexp_piped(f"iexp_int8_at_int32_to_int16_w{lanes}", "int8", "int8", "int32",
                        "int16", lanes, ks))
    out.append(iexp_piped("iexp_int8_any_b_w8", "int8", "int8", "int32", "int32", 8, ks, below=False))
    out.append(iexp_piped("iexp_int16_k1_1_w4", "int16", "int16", "int32", "int32", 4, (1, 0, 7)))
    out.append(iexp_piped("iexp_int8_stages2_w8", "int8", "int8", "int32", "int16", 8, ks, stages=2))
    for t_a, lanes, k, stages in (("int32", 8, 2**23, 4), ("int32", 4, 2**23, 1),
                                  ("int32", 2, "csr", 8), ("int16", 4, -300, 4),
                                  ("int32", 8, 2**23, 0), ("uint16", 4, 60000, 2)):
        tag = f"k{'csr' if k == 'csr' else str(k).replace('-', 'm')}_s{stages}"
        out.append(recip_piped(f"recip_{t_a}_w{lanes}_{tag}", t_a, t_a, t_a, lanes, k, stages))
    out.append(recip_piped("recip_encoder_w8_s4", "int32", "int32", "int32", 8, 2**23, 4,
                     a_range=(686, 21953)))
    for op in ("qmul", "rqadd"):
        out.append(pair(f"{op}_encoder_w8", op, "int32", "int32" if op == "qmul" else "int8",
                        "int32", "int8", 8, 2**23 if op == "qmul" else 256, -128, 127,
                        small=op == "qmul"))
        out.append(pair(f"{op}_int32_full_w4", op, "int32", "int32", "int32", "int32", 4,
                        1 << 10, int(np.iinfo(np.int32).min), int(np.iinfo(np.int32).max)))
        out.append(pair(f"{op}_int16_csr_w4", op, "int16", "int16", "int16", "int8", 4, "csr",
                        "csr", "csr"))
        out.append(pair(f"{op}_int32_d_csr_w8", op, "int32", "int8", "int32", "int8", 8, "csr",
                        0, 127))
    out.append(requant_csr("requant_csr_int32_to_int8_w8", "int32", "int32", "int8", 8))
    out.append(requant_csr("requant_csr_int32_to_int8_w4_s3", "int32", "int32", "int8", 4,
                           stages=3))
    for t_in, t_out, lanes in (("int8", "int8", 8), ("int32", "int32", 4), ("int8", "int32", 8)):
        name = t_in if t_in == t_out else f"{t_in}_to_{t_out}"
        out.append(tree(f"tree_max_{name}_w{lanes}", t_in, t_out, lanes, 3, op="max"))
        out.append(serial(f"serial_max_{name}_w{lanes}", t_in, t_out, lanes, 2, op="max"))
        out.append(tree_seed(f"tree_seed_max_{name}_w{lanes}", t_in, t_out, lanes, 3, op="max"))
        out.append(serial_seed(f"serial_seed_max_{name}_w{lanes}", t_in, t_out, lanes, 2,
                               op="max"))
    return out


def main():
    tests = fixed()
    with np.errstate(over="ignore"):
        for t_in, t_out, sizes in (("int64", "int64", (1, 2, 4)), ("int32", "int32", (2, 4, 8))):
            for lanes in sizes:
                tests.append(simd(f"simd_add_{t_in}_w{lanes}", "add", t_in, t_in,
                                         t_out, lanes))
                tests.append(simd(f"simd_mul_{t_in}_w{lanes}", "mul", t_in, t_in,
                                         t_out, lanes))
                tests.append(tree(f"tree_{t_in}_w{lanes}", t_in, t_out, lanes, 3))
                tests.append(mac(f"mac_acc_{t_in}_w{lanes}", t_in, t_in, t_out, lanes, 3))
                tests.append(mac_plain(f"mac_plain_{t_in}_w{lanes}", t_in, t_in, t_out, lanes,
                                       False))
                tests.append(mac_plain(f"mac_regout_{t_in}_w{lanes}", t_in, t_in, t_out, lanes,
                                       True))
                tests.append(serial(f"serial_{t_in}_w{lanes}", t_in, t_out, lanes, 2))
        tests.append(tree("tree_int32_to_int64_w4", "int32", "int64", 4, 2))
        tests.append(mac("mac_acc_int32_to_int64_w4", "int32", "int32", "int64", 4, 2))
        tests.append(serial("serial_int32_to_int64_w4", "int32", "int64", 4, 1))
        for depth in (1, 2, 4):
            tests.append(buffer(f"buffer_int64_w4_d{depth}", "int64", 4, depth))
            tests.append(buffer(f"buffer_int32_w4_d{depth}", "int32", 4, depth))
        # one stream (relu's): every op at int32 and int64, k random and at the edges (drawn
        # after the tests above, so theirs stay as they were)
        for t_in, lanes in (("int32", 4), ("int64", 2)):
            info = np.iinfo(NP[t_in])
            for op in ("add", "sub", "mul", "min", "max"):
                ks = [0, -1, int(info.min), int(info.max), int(rand(t_in, 1)[0])]
                for i, k in enumerate(ks):
                    tests.append(simd_k(f"simd_k_{op}_{t_in}_w{lanes}_{i}", op, t_in, t_in, lanes,
                                        k))
        tests.append(simd_k("simd_k_max_int32_to_int64_w4", "max", "int32", "int64", 4, 0))
        # axpby (axpy's): k1 baked or from its CSR, k2 unset, baked or from its CSR, at int32
        # (2 and 4 lanes), int64 (2) and an int16 b into int64; then one stream with k from its
        # CSR (drawn after the tests above, so theirs stay as they were)
        for t_a, t_b, lanes in (("int32", "int32", 2), ("int32", "int32", 4),
                                ("int64", "int64", 2), ("int64", "int16", 4)):
            for k1, k2 in ((3, None), ("csr", None), (-7, "csr"), ("csr", "csr"), ("csr", 5)):
                tag = f"k1{'r' if k1 == 'csr' else k1}" + (
                    "" if k2 is None else f"_k2{'r' if k2 == 'csr' else k2}")
                tests.append(axpby(f"axpby_{t_a}x{t_b}_w{lanes}_{tag}".replace("-", "m"), t_a,
                                   t_b, np.result_type(NP[t_a], NP[t_b]).name, lanes, k1, k2))
        tests.append(axpby("axpby_int32_to_int64_w4_k1r", "int32", "int32", "int64", 4, "csr",
                           None))
        for t_in, lanes in (("int32", 4), ("int64", 2)):
            for op in ("add", "mul", "max"):
                tests.append(simd_kcsr(f"simd_kcsr_{op}_{t_in}_w{lanes}", op, t_in, lanes))
        # LaneAccumulate (rowsum 2's) at W 1, 4 and 8: int64, int32 (whole words: 4 and 8) and
        # int32 into int64 (drawn after the tests above, so theirs stay as they were)
        for t_in, t_out, sizes in (("int64", "int64", (1, 4, 8)), ("int32", "int32", (4, 8)),
                                   ("int32", "int64", (4, 8))):
            for lanes in sizes:
                name = f"lane_acc_{t_in}" + ("" if t_in == t_out else f"_to_{t_out}")
                tests.append(lane_acc(f"{name}_w{lanes}", t_in, t_out, lanes, 3))
        # the fold's seed: TreeAccumulate and SerialAccumulate at W 1, 2 and 4,
        # int64, and int32 into int64 (drawn after the tests above, so theirs stay as they were)
        for t_in, t_out, sizes in (("int64", "int64", (1, 2, 4)), ("int32", "int64", (2, 4))):
            for lanes in sizes:
                name = t_in if t_in == t_out else f"{t_in}_to_{t_out}"
                tests.append(tree_seed(f"tree_seed_{name}_w{lanes}", t_in, t_out, lanes, 3))
                tests.append(serial_seed(f"serial_seed_{name}_w{lanes}", t_in, t_out, lanes, 2))
        # an opType wider than the inputs' result type, from the kernel's casts (int32(a) *
        # int32(b): int8 inputs' exact product); drawn last, so the tests above stay as they were
        for op, t_in, op_t, t_out, lanes in (("mul", "int8", "int32", "int32", 8),
                                              ("add", "int8", "int32", "int32", 8),
                                              ("mul", "int8", "int32", "int16", 8),
                                              ("mul", "int16", "int32", "int32", 4),
                                              ("mul", "int32", "int64", "int64", 2)):
            tests.append(simd(f"simd_{op}_{t_in}_at_{op_t}_to_{t_out}_w{lanes}", op, t_in,
                              t_in, t_out, lanes, op_t=op_t))
        tests.append(mac("mac_acc_int8_at_int32_w8", "int8", "int32", "int32", 8, 3))
        # the folds at the narrow types PACK1a runs: int8 and int16 in, int32 out
        for t_in, lanes in (("int8", 8), ("int16", 4)):
            tests.append(tree(f"tree_{t_in}_to_int32_w{lanes}", t_in, "int32", lanes, 3))
            tests.append(serial(f"serial_{t_in}_to_int32_w{lanes}", t_in, "int32", lanes, 2))
            tests.append(lane_acc(f"lane_acc_{t_in}_to_int32_w{lanes}", t_in, "int32", lanes, 3))
    # matvec_acc's worked example on TreeAccumulate at W = 2: rows (1, 2, 3, 4) . p = (1, 2, 0,
    # 1) in two beats, q = 1: 1 + 5 = 6, then 6 + 4 = 10
    t = Test("tree_seed_matvec_w2", "TreeAccumulate", ["int64", "int64"], "int64", "int64", 2,
             op="add", seed=True)
    t.step(en(fire=1, first=1), [[1, 4], [1]], [0])
    t.step(en(fire=1, first=0), [[0, 4], [7]], [6])
    t.step(EN0, [[0, 0], [0]], [10])
    tests.append(t)
    # the seeded Mac (mvt's column form): int8 x int8 into int32 and int64 at W 4 and 8,
    # random seeds (drawn last, so the tests above stay as they were)
    with np.errstate(over="ignore"):
        for out_t in ("int32", "int64"):
            for lanes in (4, 8):
                tests.append(mac_seed(f"mac_seed_int8_to_{out_t}_w{lanes}", "int8", out_t, lanes,
                                      3))
    # a Mac's bank: rows 2 and 4, int8 into int32 at W 4 and int64 at W 2, two jobs and
    # more of 2R beats (drawn last, so the tests above stay as they were)
    with np.errstate(over="ignore"):
        for rows in (2, 4):
            tests.append(mac_bank(f"mac_bank_r{rows}_int8_to_int32_w4", "int8", "int32", 4, rows,
                                  2 * rows))
            tests.append(mac_bank(f"mac_bank_r{rows}_int64_w2", "int64", "int64", 2, rows,
                                  2 * rows))
    # a seeded bank (mvt's x2): rows 2 and 4, int8 into int32 at W 4 and 8, each row's
    # first firing from the seed (drawn after the banks, so they stay as they were)
    with np.errstate(over="ignore"):
        for rows in (2, 4):
            for lanes in (4, 8):
                tests.append(mac_bank(f"mac_bank_seed_r{rows}_int8_to_int32_w{lanes}", "int8",
                                      "int32", lanes, rows, 2 * rows, seed=True))
    # one stream with k from its CSR at an opType wider than a (gesummv's literal scale: A at
    # int8 times alpha at int32); drawn last, so the tests above stay as they were
    with np.errstate(over="ignore"):
        for op in ("mul", "add", "max"):
            tests.append(simd_kcsr(f"simd_kcsr_{op}_int8_at_int32_w8", op, "int8", 8, t_op="int32"))
        tests.append(simd_kcsr("simd_kcsr_mul_int16_at_int64_w4", "mul", "int16", 4, t_op="int64"))
    # requant, axpbypcz and threshold; drawn last, so the tests above stay as they were
    with np.errstate(over="ignore"):
        tests += options()
    # the halo link; drawn last, so the tests above stay as they were
    tests += halos()
    # the encoder's blocks; drawn last, so the tests above stay as they were
    state = RNG.bit_generator.state
    with np.errstate(over="ignore"):
        tests += encoder()
    # the cross-check, drawn from the state after the halos, as it was written
    RNG.bit_generator.state = state
    with np.errstate(over="ignore", divide="ignore"):
        tests += cross()
    head = ("# The datapath classes' vectors (snax/snax_datapath.hpp), written by gen.py from "
            "NumPy; do not edit.\n")
    (HERE / "vectors.txt").write_text(head + "\n".join(t.text() for t in tests))
    print(f"wrote vectors.txt: {len(tests)} tests")


if __name__ == "__main__":
    main()
