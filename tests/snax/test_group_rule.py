#!/usr/bin/env python3
# Copyright 2026 KU Leuven.
# Licensed under the Apache License, Version 2.0, see LICENSE for details.
# SPDX-License-Identifier: Apache-2.0
"""snax/snax_group_rule.py: the dot variants against the control rule's formulas, the groups it refuses,
one unit against the unit cases (tests/snax/unit/cases) and the held seeds and drained outputs
against their hand-written group cases (tests/snax/group/cases/held_seed_*.txt, drain_*.txt).

    python3 -m unittest discover -s tests/snax -p 'test_*.py'
"""

import re
import sys
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(ROOT / "snax"))
sys.path.insert(0, str(HERE / "group"))
import gen  # noqa: E402
from snax_group_rule import GroupError, GroupRule  # noqa: E402

UNIT_CASES = HERE / "unit" / "cases"
GROUP_CASES = HERE / "group" / "cases"
CLASSES = ("busy", "stall_in", "stall_out", "flush")


def unit(name, L=0, ii=1, span=1, inputs=2):
    return dict(name=name, L=L, ii=ii, span=span, inputs=inputs)


def link(src, dst, depth=0, to_input=0):
    return {"from": src, "to": dst, "to_input": to_input, "depth": depth}


def totals(rows):
    return {k: sum(1 for r in rows if r[5] == k) for k in CLASSES}


class Dot(unittest.TestCase):
    def test_busy_cycles_are_the_formula(self):
        for v, (units, depth, fold) in gen.VARIANTS.items():
            us = [dict(name=u[0], L=u[2], ii=1, span=u[3], inputs=u[4]) for u in units]
            rule = GroupRule(us, [link(us[0]["name"], us[1]["name"], depth)])
            for n in (8, 16):
                t = n // gen.W
                for j in (1, 2):
                    ts = [t, 1] if fold == "mac" else [1, t]
                    rows, end = rule.run(j, ts, lambda c: (1, 1), lambda c: 1, 64)
                    with self.subTest(dot=v, n=n, jobs=j):
                        self.assertIsNotNone(end)
                        self.assertEqual(sum(totals(rows).values()), gen.formula(v, t, j))
                        self.assertEqual(end, gen.formula(v, t, j))




class Refused(unittest.TestCase):
    def test_a_fork(self):
        with self.assertRaisesRegex(GroupError, r"unit a has 2 out-edges \(a fork of links\)"):
            GroupRule([unit("a"), unit("b", inputs=0), unit("c", inputs=0)],
                      [link("a", "b"), link("a", "c")])

    def test_a_cycle(self):
        with self.assertRaisesRegex(GroupError, "cycle"):
            GroupRule([unit("a"), unit("b")], [link("a", "b"), link("b", "a")])

    def test_two_chains(self):
        with self.assertRaisesRegex(GroupError, "the chains ending at a and at b: no fork joins them"):
            GroupRule([unit("a"), unit("b")], [])

    def test_two_links_into_one_input(self):
        with self.assertRaisesRegex(GroupError, "c: two links into its input 0; each input has one"):
            GroupRule([unit("a"), unit("b"), unit("c", inputs=0)], [link("a", "c"), link("b", "c")])

    def test_an_unknown_unit(self):
        with self.assertRaisesRegex(GroupError, "no unit c"):
            GroupRule([unit("a"), unit("b")], [link("a", "c")])


class Fork(unittest.TestCase):
    """Two chains on one reader: bicg's one pass at N = W, q by vmul -> sum, s by mac."""

    def group(self, depth=1, **kw):
        us = [unit("vmul"), unit("sum", L=1, inputs=0), unit("mac", L=1)]
        return GroupRule(us, [link("vmul", "sum", depth)], forks=[[("vmul", 0), ("mac", 0)]],
                         **kw)

    def test_unequal_firings_never_end(self):
        # NB (D189): LOWER refuses this; the group waits for mac's partner for ever
        _, end = self.group().run([4, 2], [1, 1, 4], lambda c: (1, 1, 1), lambda c: (1, 1), 64)
        self.assertIsNone(end)

    def test_several_chains_take_jobs_and_ready_per_output(self):
        with self.assertRaisesRegex(GroupError, "jobs 4: a group of 2 chains takes one per"):
            self.group().firings_per_run(4, [1, 1, 4])
        with self.assertRaisesRegex(GroupError, r"ready \[1\]: one per output, 2"):
            self.group().run([4, 1], [1, 1, 4], lambda c: (1, 1, 1), lambda c: [1], 4)

    def test_with_every_input_there_the_run_is_the_longer_chains(self):
        for depth in (0, 1):
            rows, end = self.group(depth).run([4, 1], [1, 1, 4], lambda c: (1, 1, 1),
                                              lambda c: (1, 1), 32)
            q = GroupRule([unit("vmul"), unit("sum", L=1, inputs=0)], [link("vmul", "sum", depth)])
            mac = GroupRule([unit("mac", L=1)], [])
            alone = [q.run(4, [1, 1], lambda c: (1, 1), lambda c: 1, 32)[1],
                     mac.run(1, [4], lambda c: (1, 1), lambda c: 1, 32)[1]]
            with self.subTest(depth=depth):
                self.assertEqual(end, max(alone))


class Join(unittest.TestCase):
    """gesummv's one group: x forked to two dot rows (mul -> sum, T = N // W beats a row), both
    sums linked into one axpby (y = alpha tmp1 + beta tmp2), one sum a row each."""

    T, ROWS = 8, 4

    def group(self, d1=0, d2=0, l2=1, forked=True):
        us = [unit("mul_a"), unit("sum_a", L=1, inputs=0), unit("mul_b"),
              unit("sum_b", L=l2, inputs=0), unit("axpby", L=1, inputs=0)]
        links = [link("mul_a", "sum_a"), link("sum_a", "axpby", d1, 0),
                 link("mul_b", "sum_b"), link("sum_b", "axpby", d2, 1)]
        return GroupRule(us, links, forks=[[("mul_a", 1), ("mul_b", 1)]] if forked else ())

    def beats(self):
        return [1, self.T, 1, self.T, 1]

    def go(self, g, valid=None, ready=lambda c: 1, cycles=400):
        n = 3 if g.forks else 4
        return g.run(self.ROWS, self.beats(), valid or (lambda c: (1,) * n), ready, cycles)

    def test_one_chain_one_jobs(self):
        g = self.group()
        self.assertEqual(g.outputs, [4])
        self.assertEqual(g.chain, [0] * 5)
        rows = self.ROWS * self.T
        self.assertEqual(g.firings_per_run(self.ROWS, self.beats()),
                         [rows, rows, rows, rows, self.ROWS])

    def test_wires_run_as_one_dot_row_and_the_axpby(self):
        # every input there: the dots' ROWS * T beats, sum's latency, then the axpby's
        dot = GroupRule([unit("mul"), unit("sum", L=1, inputs=0)], [link("mul", "sum")])
        alone = dot.run(self.ROWS, [1, self.T], lambda c: (1, 1), lambda c: 1, 400)[1]
        rows, end = self.go(self.group())
        self.assertEqual(end, alone + 1)
        self.assertEqual(sum(r[2][4][0] for r in rows), self.ROWS)
        self.assertFalse(any(r[5] == "stall_out" for r in rows))

    def test_buffers_on_both_sides_add_a_cycle(self):
        _, wires = self.go(self.group())
        for d in (1, 2):
            with self.subTest(d=d):
                rows, end = self.go(self.group(d, d))
                self.assertEqual(end, wires + 1)
                self.assertEqual(sum(r[2][4][0] for r in rows), self.ROWS)

    def test_a_buffer_on_one_side_costs_a_cycle_a_row(self):
        # a buffer's beat shows the cycle after its push: one branch a cycle later, so the
        # other's sum waits a cycle a row, frozen, and holds the fork
        _, wires = self.go(self.group())
        for d1, d2 in ((1, 0), (0, 1)):
            with self.subTest(d1=d1, d2=d2):
                self.assertEqual(self.go(self.group(d1, d2))[1], wires + self.ROWS)

    def test_a_longer_branch_stalls_the_other_and_ends(self):
        # sum_b's latency 3: sum_a's row waits, frozen, and holds x's fork; no deadlock
        _, wires = self.go(self.group())
        _, end = self.go(self.group(l2=3))
        self.assertEqual(end, wires + 2 * self.ROWS)  # the gap, 2 cycles, a row
        # a buffer as deep as the gap on the short side takes the stalls back
        _, end = self.go(self.group(d1=2, l2=3))
        self.assertEqual(end, wires + 2)

    def test_stalls_on_inputs_and_output_end_with_every_firing(self):
        import random
        for seed in range(20):
            rnd = random.Random(seed)
            v = [tuple(rnd.random() < 0.7 for _ in range(3)) for _ in range(2000)]
            r = [rnd.random() < 0.6 for _ in range(2000)]
            for d1, d2 in ((0, 0), (1, 1), (1, 0)):
                rows, end = self.go(self.group(d1, d2), lambda c: v[c], lambda c: r[c], 2000)
                with self.subTest(seed=seed, d1=d1, d2=d2):
                    self.assertIsNotNone(end)
                    fired = [sum(x[2][k][0] for x in rows) for k in range(5)]
                    self.assertEqual(fired, self.group().firings_per_run(self.ROWS, self.beats()))

    def test_a_join_without_a_fork(self):
        # two readers: each branch stalls on its own; the axpby waits for both
        rows, end = self.go(self.group(forked=False), lambda c: (1, 1, c % 3 != 0, 1))
        self.assertIsNotNone(end)
        self.assertEqual(sum(r[2][4][0] for r in rows), self.ROWS)

    def test_unequal_branches_behind_a_fork_never_end(self):
        # NB (D189): LOWER refuses this, as for a fork's heads; sum_b's rows of 2 T beats
        # want mul_b to fire twice as often as mul_a, which the fork never allows
        g = self.group()
        _, end = g.run(self.ROWS, [1, self.T, 1, 2 * self.T, 1], lambda c: (1, 1, 1),
                       lambda c: 1, 2000)
        self.assertIsNone(end)


class ForkRefused(unittest.TestCase):

    def test_a_member_fed_by_a_link(self):
        with self.assertRaisesRegex(GroupError, "sum is fed by a link; a fork feeds chains' heads"):
            GroupRule([unit("mul"), unit("sum", inputs=1), unit("mac")], [link("mul", "sum")],
                      forks=[[("sum", 0), ("mac", 0)]])

    def test_a_seed(self):
        with self.assertRaisesRegex(GroupError, "mac has no outer input 1 that is not its seed"):
            GroupRule([unit("a"), dict(unit("mac"), seed=True)], [],
                      forks=[[("a", 0), ("mac", 1)]])

    def test_a_span(self):
        with self.assertRaisesRegex(GroupError, "b has span 4"):
            GroupRule([unit("a"), unit("b", span=4)], [], forks=[[("a", 0), ("b", 0)]])

    def test_one_member(self):
        with self.assertRaisesRegex(GroupError, "gives one input to two or more units"):
            GroupRule([unit("a")], [], forks=[[("a", 0)]])

    def test_an_input_in_two_forks(self):
        with self.assertRaisesRegex(GroupError, "a.0 is in another fork too"):
            GroupRule([unit("a"), unit("b"), unit("c")], [],
                      forks=[[("a", 0), ("b", 0)], [("a", 0), ("c", 0)]])

    def test_outputs_that_are_not_the_sinks(self):
        with self.assertRaisesRegex(GroupError, r"outputs \['mul', 'mac'\]: each chain's sink"):
            GroupRule([unit("mul"), unit("sum", inputs=0), unit("mac")], [link("mul", "sum")],
                      output=["mul", "mac"], forks=[[("mul", 0), ("mac", 0)]])


class Bank(unittest.TestCase):
    """A banked Mac with r held: one job of M rows, ROWS beats a row."""

    def mac(self, rows=2, hold=(1,)):
        return GroupRule([dict(unit("mac", L=1), rows=rows, hold=list(hold))], [])

    def test_refused(self):
        for kw, text in (({"rows": 0}, "a bank has one row or more"),
                         ({"rows": 1, "hold": [1]}, "neither a bank nor hold_beats"),
                         ({"rows": 2, "hold": [2]}, "not an outer input of its own")):
            with self.subTest(**kw), self.assertRaisesRegex(GroupError, text):
                GroupRule([dict(unit("mac", L=1), **kw)], [])
        with self.assertRaisesRegex(GroupError, "it is a chain's sink"):
            GroupRule([dict(unit("mac", L=1), rows=2), unit("sum", L=1, inputs=0)],
                      [link("mac", "sum")])
        with self.assertRaisesRegex(GroupError, "T 5 is not a multiple of its 2 rows"):
            self.mac().run(1, [5], lambda c: (1, 1), lambda c: 1, 4)


class HoldBeats(unittest.TestCase):
    """A unit without a bank that holds (hold_beats H): exp (SimdLanes, b held) -> a wire -> sum
    (TreeAccumulate, T = H), as the hold_beats_* group cases."""

    def group(self, **exp):
        return GroupRule([dict(unit("exp"), **exp), unit("sum", L=1, inputs=0)],
                         [link("exp", "sum")])

    def test_b_is_needed_only_every_h_firings(self):
        """b's valid low on every firing but each row's first costs no cycle."""
        h, jobs = 4, 3
        rule = self.group(hold_beats=h, hold=[1])
        full, _ = rule.run(jobs, [1, h], lambda c: (1, 1), lambda c: 1, 64)
        firing = [c for c, r in enumerate(full) if r[2][0][0]]
        rule = self.group(hold_beats=h, hold=[1])
        sparse, end = rule.run(jobs, [1, h], lambda c: (1, int(c in firing[::h])),
                               lambda c: 1, 64)  # fmt: skip
        self.assertEqual(totals(sparse), totals(full))
        self.assertEqual(sum(r[2][0][0] for r in sparse), jobs * h)

    def test_refused(self):
        with self.assertRaisesRegex(GroupError, "neither a bank nor hold_beats"):
            self.group(hold=[1])
        with self.assertRaisesRegex(GroupError, "hold_beats 2, rows 2"):
            GroupRule([dict(unit("mac", L=1), rows=2, hold_beats=2, hold=[1])], [])
        with self.assertRaisesRegex(GroupError, "a held link is a buffer into a bank"):
            GroupRule([unit("a", inputs=1), dict(unit("b", inputs=1), hold_beats=2)],
                      [dict(link("a", "b", 1, 1), hold=True)])


class Atax(unittest.TestCase):
    """atax's one group: vmul -> sum gives t[i] once a row into mac's bank over a held link
    (y += A[i] t[i]); mac reads A again, or takes vmul's forked A through a buffer of depth D.
    T = N // W beats a row, the bank has ROWS = T rows, M rows of A."""

    def units(self, rows, mac_inputs):
        return [unit("vmul"), unit("sum", L=1, inputs=0),
                dict(unit("mac", L=1, inputs=mac_inputs), rows=rows)]

    def links(self, depth=1):
        return [link("vmul", "sum", 1), dict(link("sum", "mac", depth, 1), hold=True)]

    def two_reads(self, m, rows):
        g = GroupRule(self.units(rows, 1), self.links())
        return g, g.run(1, [1, rows, m * rows], lambda c: (1, 1, 1), lambda c: 1, 2000)[1]

    def one_read(self, m, rows, depth):
        g = GroupRule(self.units(rows, 0), self.links(),
                      forks=[[("vmul", 0)]], fork_links=[{"fork": 0, "to": "mac", "to_input": 0,
                                                          "depth": depth}])
        return g.run(1, [1, rows, m * rows], lambda c: (1, 1), lambda c: 1, 2000)[1]

    def test_t_is_taken_once_a_row(self):
        # sum fires T times a row and gives once; mac fires T times a row and takes t once
        for m, rows in ((3, 2), (64, 8), (64, 4)):
            g, end = self.two_reads(m, rows)
            with self.subTest(m=m, rows=rows):
                self.assertEqual(g.firings_per_run(1, [1, rows, m * rows]), [m * rows] * 3)
                self.assertIsNotNone(end)
                # t[0] after vmul's T beats and sum's latency, then one row a T cycles
                self.assertEqual(end, rows + 3 + m * rows)

    def test_a_buffer_of_t_plus_2_runs_as_a_second_read(self):
        for m, rows in ((3, 2), (64, 8), (64, 4)):
            with self.subTest(m=m, rows=rows):
                self.assertEqual(self.one_read(m, rows, rows + 2), self.two_reads(m, rows)[1])

    def test_a_buffered_branch_joins_two_chains(self):
        # t still from L1: the Mac a chain of its own, A through the buffer (atax_v4 before t's link)
        g = GroupRule(self.units(2, 1), [link("vmul", "sum", 1)], forks=[[("vmul", 0)]],
                      fork_links=[{"fork": 0, "to": "mac", "to_input": 0, "depth": 4}])
        self.assertEqual(g.firings_per_run([3, 1], [1, 2, 6]), [6, 6, 6])  # M t[i], one y
        self.assertIsNotNone(g.run([3, 1], [1, 2, 6], lambda c: (1, 1, 1), lambda c: [1, 1], 2000)[1])

    def test_a_sliced_input_beside_the_buffer(self):
        # vmul's A and x two slices to a word (int8 at W = 4): the buffer runs beside the slicers
        g = GroupRule(self.units(2, 0), self.links(), forks=[[("vmul", 0)]],
                      fork_links=[{"fork": 0, "to": "mac", "to_input": 0, "depth": 4}])
        _, end = g.run(1, [1, 2, 6], lambda c: (1, 1), lambda c: 1, 2000, 1, [2, 2])
        self.assertIsNotNone(end)

    def test_a_buffer_of_t_stalls(self):
        for m, rows in ((3, 2), (64, 8)):
            end = self.one_read(m, rows, rows)
            with self.subTest(m=m, rows=rows):
                self.assertIsNotNone(end)
                self.assertGreater(end, self.two_reads(m, rows)[1])

    def test_a_buffer_below_t_never_ends(self):
        # NB (D196): LOWER refuses D < T; the fork waits for room that mac's first t never frees
        for m, rows in ((3, 2), (64, 8)):
            with self.subTest(m=m, rows=rows):
                self.assertIsNone(self.one_read(m, rows, rows - 1))

    def test_refused(self):
        with self.assertRaisesRegex(GroupError, "a held link is a buffer into a bank"):
            GroupRule(self.units(1, 1), self.links())
        with self.assertRaisesRegex(GroupError, "a held link is a buffer into a bank"):
            GroupRule(self.units(2, 1), self.links(depth=0))
        for depth, text in ((0, "a buffer of depth 1 or more"),
                            (2, "not after the fork's units")):
            to = "mac" if depth == 0 else "vmul"
            with self.subTest(depth=depth), self.assertRaisesRegex(GroupError, text):
                GroupRule(self.units(2, 0), self.links(), forks=[[("vmul", 0)]],
                          fork_links=[{"fork": 0, "to": to, "to_input": 0, "depth": depth}])


class Halo(unittest.TestCase):
    """A halo: the row blur's taps from one stream, its link of H beats loaded N + H
    times a run, the unit firing N times, the run H cycles longer than N alone."""

    def blur(self, held, inputs=1, source=0):
        return GroupRule([unit("blur", inputs=inputs)], [],
                         halos=[{"to": "blur", "input": source, "held": held}])

    def test_n_firings_n_plus_h_loads(self):
        for n, held in ((1, 1), (1, 2), (6, 1), (6, 2), (64, 1), (3, 4)):
            with self.subTest(n=n, held=held):
                m = self.blur(held)
                rows, end = m.run(n, [1], lambda c: (1,), lambda c: 1, n + held + 4)
                self.assertEqual(sum(r[2][0][0] for r in rows), n)
                self.assertEqual(sum(x[0] for x in m.loads), n + held)
                self.assertEqual(end, n + held)  # busy n + H cycles, every one a load

    def test_a_linked_producer_fires_n_times(self):
        for depth in (0, 1, 2):
            with self.subTest(depth=depth):
                m = GroupRule([unit("gray", inputs=1), unit("blur", inputs=0)],
                              [link("gray", "blur", depth)],
                              halos=[{"to": "blur", "input": "link", "held": 2}])
                rows, end = m.run(8, [1, 1], lambda c: (1,), lambda c: 1, 20)
                self.assertEqual([sum(r[2][k][0] for r in rows) for k in (0, 1)], [8, 8])
                self.assertEqual(sum(x[0] for x in m.loads), 10)
                self.assertEqual(end, 10 + (depth > 0))

    def test_refused(self):
        for kw, text in (({"held": 0}, "holds 1 beat or more"),
                         ({"inputs": 1, "source": 1}, "not an outer input of its own"),
                         ({"source": "link"}, "has no in-edge")):
            held = kw.pop("held", 1)
            with self.subTest(**kw), self.assertRaisesRegex(GroupError, text):
                self.blur(held, **kw)
        with self.assertRaisesRegex(GroupError, "a unit of span 1"):
            GroupRule([unit("blur", span=2, inputs=1)], [],
                      halos=[{"to": "blur", "input": 0, "held": 1}])
        with self.assertRaisesRegex(GroupError, "no unit"):
            GroupRule([unit("blur", inputs=1)], [], halos=[{"to": "x", "input": 0, "held": 1}])
        with self.assertRaisesRegex(GroupError, "a second halo"):
            GroupRule([unit("blur", inputs=2)], [], halos=[
                {"to": "blur", "input": 0, "held": 1}, {"to": "blur", "input": 1, "held": 1}])


def unit_case(path):
    """A unit case's header and its cycle lines: per cycle the input valids, the output's
    ready, then the expected fire, push and busy."""
    head, cycles, in_cycles = {}, [], False
    for line in path.read_text().splitlines():
        line = line.split("#", 1)[0].split()
        if not line:
            continue
        if in_cycles:
            cycles.append([int(x) for x in line])
        elif line[0] == "cycles":
            in_cycles = True
        else:
            head.setdefault(line[0], []).append(line[1:])
    return head, cycles


class OneUnit(unittest.TestCase):
    """A group of one unit and no links is the unit cases' rule: every case with one start, in
    cycle 0, stepped through the rule, cycle by cycle and its run line."""

    CASES = sorted(p for p in UNIT_CASES.glob("*.txt")
                   if re.findall(r"^start ", p.read_text(), re.M) == ["start "]
                   and re.search(r"^start 0 \d+ \d+ taken$", p.read_text(), re.M))

    def test_there_are_cases(self):
        self.assertGreaterEqual(len(self.CASES), 3)

    def test_the_unit_cases(self):
        for path in self.CASES:
            head, cycles = unit_case(path)
            n_in = int(head.get("inputs", [["2"]])[0][0])
            _, jobs, t, _ = head["start"][0]
            rule = GroupRule([unit("u", L=int(head.get("latency", [["0"]])[0][0]),
                                   ii=int(head.get("ii", [["1"]])[0][0]), inputs=n_in)], [])
            rows, end = rule.run(int(jobs), [int(t)], lambda c: cycles[c][:n_in],
                                 lambda c: cycles[c][n_in], len(cycles))
            with self.subTest(case=path.stem):
                got = [[*r[2][0], r[4]] for r in rows]
                self.assertEqual(got, [c[n_in + 1:] for c in cycles])
                cls = totals(rows)
                run = (f"index=0 firings={sum(r[2][0][0] for r in rows)} "
                       + " ".join(f"{k}={cls[k]}" for k in CLASSES))
                self.assertEqual(head["expect"][0], ["run", *run.split()])


class HeldSeed(unittest.TestCase):
    """The held seeds, before their job or a job ahead, and the drained outputs against their cases,
    the expectations written by hand that tb.cpp checks the C++ rule against and snax-forge's
    Chisel its GroupCtrl: one unit alone each, its unit line's options (parts, seed_jobs, ahead,
    drain), the pop and drain columns."""

    CASES = {"held_seed_p2_f3": 18, "held_seed_ahead_p2_f3": 17, "drain_p4_f3": 17,
             "held_seed_ahead_drain_p3_d2": 14}

    def mac(self, **kw):
        return GroupRule([dict(unit("mac", L=1, inputs=3), **{"seed": True, **kw})], [])

    def test_the_hand_written_cases(self):
        for name, last in self.CASES.items():
            with self.subTest(case=name):
                head, cycles = {}, []
                lines = iter((GROUP_CASES / f"{name}.txt").read_text().splitlines())
                for raw in lines:
                    line = raw.split("#")[0].split()
                    if line == ["cycles"]:
                        break
                    if line:
                        head[line[0]] = line[1:]
                for raw in lines:
                    line = raw.split("#")[0].replace("|", " ").split()
                    if line:
                        cycles.append([int(x) for x in line])
                u = head["unit"]
                opt = dict(zip(u[12::2], map(int, u[13::2])))
                cfg = dict(unit(u[0], L=int(u[3]), inputs=int(u[11])), seed=bool(opt.get("seed")))
                cfg.update({k: v for k, v in (("seed_parts", opt.get("parts")),
                                              ("seed_ahead", bool(opt.get("ahead"))),
                                              ("drain", bool(opt.get("drain")))) if v})
                rule = GroupRule([cfg], [])
                ins = int(u[11])
                rows, end = rule.run(int(head["jobs"][0]), [int(u[9])], lambda c: cycles[c][:ins],
                                     lambda c: cycles[c][ins], len(cycles),
                                     seed_jobs=[opt.get("seed_jobs", 1)],
                                     drain=[opt.get("drain", 1)])
                got = [[*r[2][0], *(p if "parts" in opt else []),
                        *(d if "drain" in opt else []), r[4]]
                       for r, p, d in zip(rows, rule.pops, rule.drains)]
                self.assertEqual(got, [c[ins + 1:] for c in cycles])
                cls = totals(rows)
                run = (f"index=0 firings={sum(r[2][0][0] for r in rows)} "
                       + " ".join(f"{k}={cls[k]}" for k in CLASSES))
                self.assertEqual(head["expect"], ["run", *run.split()])
                self.assertEqual(end, last)

    def test_ahead_pays_only_the_first_load(self):
        """Every seed there and P at most T F: E - s is the unheld run's J T + L plus P once."""
        for parts, seed_jobs, jobs in ((1, 1, 3), (2, 1, 6), (2, 3, 6), (4, 2, 6)):
            rule = self.mac(seed_parts=parts, seed_ahead=True)
            rows, end = rule.run(jobs, [2], lambda c: (1, 1, 1), lambda c: 1, 64,
                                 seed_jobs=[seed_jobs])
            with self.subTest(parts=parts, seed_jobs=seed_jobs):
                self.assertEqual(end, jobs * 2 + 1 + parts)
                self.assertEqual(sum(p[0] for p in rule.pops), parts * -(-jobs // seed_jobs))

    def test_a_drain_within_its_job_adds_its_parts_once(self):
        """Every input there and P at most T: E - s is the undrained run's J T + L plus P."""
        for parts, t, jobs in ((1, 1, 3), (2, 2, 4), (4, 4, 2), (3, 8, 3)):
            rule = GroupRule([dict(unit("sum", L=1, inputs=1), drain=True)], [])
            rows, end = rule.run(jobs, [t], lambda c: (1,), lambda c: 1, 64, drain=[parts])
            with self.subTest(parts=parts, t=t):
                self.assertEqual(end, jobs * t + 1 + parts)
                self.assertEqual(sum(d[0] for d in rule.drains), parts * jobs)

    def test_a_load_adds_its_parts(self):
        """Every seed there: E - s is the unheld run's J T + L plus P cycles a load."""
        for parts, seed_jobs, jobs in ((1, 1, 3), (2, 3, 6), (4, 6, 6), (4, 2, 6)):
            rule = self.mac(seed_parts=parts)
            rows, end = rule.run(jobs, [2], lambda c: (1, 1, 1), lambda c: 1, 64,
                                 seed_jobs=[seed_jobs])
            with self.subTest(parts=parts, seed_jobs=seed_jobs):
                self.assertEqual(end, jobs * 2 + 1 + parts * -(-jobs // seed_jobs))
                self.assertEqual(sum(p[0] for p in rule.pops), parts * -(-jobs // seed_jobs))

    def test_refused(self):
        for kw, text in (({"seed_parts": 2, "seed": False}, "seed_parts 2; a held seed is a "
                          "seeded unit's"),
                         ({"seed_parts": 2, "rows": 2}, "not a bank's"),
                         ({"seed_parts": -1}, "one part or more"),
                         ({"seed_ahead": True}, "only a held seed is loaded ahead"),
                         ({"drain": True, "rows": 2}, "a drained output is a chain's sink's")):
            with self.subTest(kw=kw), self.assertRaisesRegex(GroupError, text):
                self.mac(**kw)

    def test_a_drain_on_a_linked_unit_is_refused(self):
        with self.assertRaisesRegex(GroupError, "a drained output is a chain's sink's"):
            GroupRule([dict(unit("mul"), drain=True), unit("sum", L=1, inputs=0)],
                      [link("mul", "sum")])


if __name__ == "__main__":
    unittest.main()
