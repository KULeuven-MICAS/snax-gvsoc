#
# Copyright 2026 KU Leuven.
# Licensed under the Apache License, Version 2.0, see LICENSE for details.
# SPDX-License-Identifier: Apache-2.0
#

"""A group's control rule, snax-forge's, in plain Python: the twin of
snax_group.hpp's SnaxGroupRule, with no GVSoC import, so tests/snax/group/gen.py writes the
group cases from it and snax-forge can import it from the submodule.

    GroupRule(units, links, output=None, forks=(), fork_links=(), halos=()).run(jobs, job_beats,
        valid, ready, cycles) -> (rows, end)

A unit is a dict: ``name``, ``L`` (latency), ``ii``, ``span`` (the cycles it reads one beat in
place), ``inputs`` (its count of outer inputs, from the streamer) and ``seed`` (optional, false
by default: its last outer input is a fold's or a Mac's seed, one beat per job). A broadcast
input is wires between its slicer or reader and the lanes: the rule does not see it. A link is an edge
``{"from", "to", "to_input", "depth"}``: the producer's and the consumer's names, the
consumer's input it drives (the datapaths use it, the rule does not), and its depth D (0 a
wire, >= 1 a buffer of D beats). ``output`` names the unit that owns the group's outer output;
by default the sink, the unit without an out-edge.

Each cycle has two passes over the units in a topological order:

- forward, what each unit offers whatever its room: unit k's input has a beat (avail_k) when
  its outer inputs all have one (a seeded unit's seed only on its job's first beat, d = 0:
  fire = a.valid and (not first or seed.valid); the seed is taken with that firing,
  seed.ready = fire and first) and every in-edge offers one, a wire what its producer offers
  this cycle (its pipeline's head, or with L = 0 a firing that gives), a buffer its oldest beat
  (occupancy > 0);
- backward, in reverse order, whether each unit has room (room_k): the outer output's ready for
  the unit owning it, and every out-edge takes, a wire when its consumer fires, a buffer when
  occupancy < D or its consumer fires; a unit whose head (or with L = 0 a giving firing) has no
  room is frozen. A unit not frozen reads its input when it wants to and its input has a beat,
  at every span: lane l in place at span S, firing on lane S - 1; at span 1 the read is its
  firing.

Unit k fires n_k times per run: JOBS * T for the sink, n_succ * T_k for a unit before it (each
firing of its consumer takes one of its results, one per T_k firings). The cycle's class is
judged at the units owning the outer outputs: stall_out (one is frozen) > busy (any unit fires,
reads or is in its II gap) > stall_in (a unit with outer inputs wants to fire and one has no
beat) > flush.

A group is one or more chains: each the units whose links lead to one sink, which owns one
outer output. A unit may take links on several of its inputs (a join, one link an input): its
input has a beat when every one offers, and each producer gives one result a firing of it, so
a chain is a tree of links ending at its sink. A unit with two out-edges (a fork of links),
two links into one input or a cycle is refused (GroupError), as snax_cfg.py's ``gen.chain``.
Branches into a join behind one fork fire alike (LOWER checks it, as for a fork's heads);
one with a shorter latency waits, frozen, for the other. Chains meet only at a
fork of an outer input, ``forks``: lists of ``(unit, j)``, unit's j-th outer input, each a
head's and none a seed or of a unit of span > 1. One reader gives such an input to every
member: in valid(c) it appears once, at its first member's place, and its beat is taken only
when every member fires, so a member that would fire waits while another cannot. Several
chains take ``jobs``, ``ready`` and ``d_out`` per output, in ``outputs``' order (the sinks in
unit order unless ``output`` lists them); a unit fires JOBS of its own chain times the T
over itself and the units after it. The cycle is stall_out when any output's unit is frozen;
the run ends when every chain has.

A banked unit has ``rows`` R (``ROWS``, default 1): its sums are R rows, one a firing
in turn, so a job of T firings (T a multiple of R) starts each row on its first R firings
(``first``, a seed taken on each) and gives R results, one on each of its last R firings (a
row is done when the job's last pass adds into it). It is a chain's sink. Its ``hold``
(optional, outer input places among its own) are read once every R firings and kept:
such an input needs its beat only on the firings where fired mod R = 0, and its reader's beat
(a slicer's slice) is taken there. A link with ``hold`` into a banked unit is held the same way:
its beat is needed and taken on those firings only, so the consumer takes one result of its
producer every R firings (n_producer = n_consumer / R * T_producer); its depth is 1 or more.

A unit without a bank may hold too, ``hold_beats`` H (``HOLD_BEATS``, the task's): its ``hold``
inputs are taken where fired mod H = 0 and kept for H firings, as a bank's for its rows. Its
rows stay 1, so it is no sink and gives one result a firing as before; a link into it is not
held.

A fork may also give its beat to a unit further down a chain through a buffer, ``fork_links``:
``{"fork", "to", "to_input", "depth"}``, the fork's index in ``forks``, the consumer (after
every member of the fork in the order) and its input, and the buffer's depth D >= 1. The fork's
beat is taken when every member fires and every such buffer has room (occupancy < D, or its
consumer fires); the consumer's input has a beat when its buffer holds one, popped on each of
its firings. A buffer shallower than the beats the consumer waits through never ends the run
(LOWER refuses it).

With ``d_out`` above 1 the outer output goes through a packer (snax_group.hpp's
SnaxPacker): the owning unit's outer room is ``ready`` only on a push that sends the word (its
slice is d_out - 1, or the push is the run's last result, from the count of pushes), true on a
push the packer keeps; ``sent`` lists, per cycle, whether a word went to the writer.

With ``d_in`` above 1 on an outer input, a slicer (snax_group.hpp's SnaxSlicer) sits
between its reader and the unit: the rule sees its held word (``full``), not the reader's
valid; a firing (a seed's take) pops a slice, the d_in-th clears ``full``; it takes the
reader's word when empty or on that last pop, only in busy cycles, so the word shows the
cycle after. ``took`` lists, per cycle, whether each sliced input took a word.

A halo, ``halos``: ``{"to", "input", "held"}``, unit ``to``'s window taps fed by
one stream, its first tap's: ``input`` the unit's outer input j (its reader's, or its slicer's)
or ``"link"`` (its in-edge), and H = ``held``, the beats the halo link holds. The link loads
N + H times a run, N the unit's firings: load i pops the source when i < N (else it loads a
zero, the flush) and fires the unit when i >= H (else it only fills). A fill load needs the
source's beat (none in the flush) and no room; a firing load is the unit's firing, which needs
the source's beat only while i < N. A link source's beat is popped by the load, not the
firing, so a wire's producer gives when the halo loads. ``loads`` lists, per cycle, whether
each halo loaded. The unit is of span 1, no bank, and the source not its seed nor forked.

A held seed, ``seed_parts`` P on a seeded unit (not a bank's): a register of the seed's
beat, filled from the seed's port in P parts, one a beat, and kept for SEED_JOBS F jobs
(``seed_jobs`` per unit to ``run``, 1 by default). At a job's first beat whose job
(fired // T, from 0 each run) is a multiple of F, the unit first pops the P parts, one a cycle
while its seed has a beat (its valid in valid(c)), then fires the job from the register in a
later cycle; every other job fires from the register and never reads the port. No prefetch: the
pops start once the unit is at that job's first beat and has firings left, so a load adds P
cycles. A pop is busy; a part missing when wanted is stall_in. ``pops`` lists, per cycle, whether
each held seed (in unit order) popped a part.

A held seed loaded ahead, ``seed_ahead`` (true, with ``seed_parts``): a second register takes the
next load's parts, popped one a cycle while it is free, the seed has a beat and the run has loads
left, so load 0 from the start and each later one during the jobs before it. It is free once its
load is swapped in, in that swap's cycle too. A load is swapped in by its first job's first
firing, which waits until the load is whole (stall_in while a part is missing), so only the run's
first load costs P cycles before a firing, and a job of fewer beats than P waits for the rest.

A drained output, ``drain`` (true, on a chain's sink without a bank): its results go into a
register that leaves in P parts, ``drain`` per unit to ``run`` (the parts at the run's type), one
a cycle while the output is ready, from the cycle after the push. The unit has room for a push
only when the register is empty or its last part leaves in that cycle, so a job that ends before
the previous drain is out waits (stall_out). A part sent is busy, a part held for the writer
stall_out, and the run ends once the register is empty. ``drains`` lists, per cycle, whether each
drained output (in unit order) sent a part.
"""


class GroupError(ValueError):
    """A group the rule does not run (see the module doc)."""


class GroupRule:
    """The control rule over edges: per unit its firings (its job_beats_counter their remainder
    mod T), its L-deep pipeline, its II gap and lane counter; per buffer its occupancy."""

    def __init__(self, units, links, output=None, forks=(), fork_links=(), halos=()):
        self.units = units
        index = {u["name"]: k for k, u in enumerate(units)}
        if len(index) != len(units):
            raise GroupError("two units share a name")
        self.links = []
        for e in links:
            for end in ("from", "to"):
                if e[end] not in index:
                    raise GroupError(f"link {e['from']} -> {e['to']}: no unit {e[end]}")
            self.links.append(dict(e, src=index[e["from"]], dst=index[e["to"]]))
        n = len(units)
        self.ins = [[i for i, e in enumerate(self.links) if e["dst"] == k] for k in range(n)]
        self.outs = [[i for i, e in enumerate(self.links) if e["src"] == k] for k in range(n)]
        for k, u in enumerate(units):
            if len(self.outs[k]) > 1:
                raise GroupError(f"unit {u['name']} has {len(self.outs[k])} out-edges (a fork "
                                 "of links): a unit gives its results to one link")
            fed = [self.links[i].get("to_input", 0) for i in self.ins[k]]
            if len(set(fed)) < len(fed):
                raise GroupError(f"unit {u['name']}: two links into its input "
                                 f"{max(fed, key=fed.count)}; each input has one")
        self.order = self._topological()
        sinks = [k for k in range(n) if not self.outs[k]]
        names = [output] if isinstance(output, str) else output
        self.outputs = sinks if names is None else [index[x] for x in names]
        self.output = self.outputs[0]
        # each unit's chain: the output its path of links ends at (a join's producers all
        # end at its sink)
        self.chain = [None] * n
        for o, k in enumerate(sinks):
            todo = [k]
            while todo:
                k = todo.pop()
                self.chain[k] = o
                todo += [self.links[i]["src"] for i in self.ins[k]]
        if names is not None and sorted(self.outputs) != sinks:
            raise GroupError(f"outputs {list(names)}: each chain's sink owns one, "
                             + ", ".join(units[k]["name"] for k in sinks))
        self.chain = [self.outputs.index(sinks[o]) for o in self.chain]
        self.forks = [[(index[u], j) for u, j in f] for f in forks]
        self.fork_links = []
        for e in fork_links:
            if e["to"] not in index or not 0 <= e["fork"] < len(self.forks):
                raise GroupError(f"fork link {e}: no unit {e['to']} or no fork {e['fork']}")
            self.fork_links.append(dict(e, dst=index[e["to"]]))
        self._check_forks()
        self._check_fork_links()
        self._check_banks()
        self.halos = [dict(h, dst=index.get(h["to"])) for h in halos]
        self._check_halos()
        if len(sinks) > 1:
            joined = list(range(len(sinks)))

            def root(o):
                while joined[o] != o:
                    o = joined[o]
                return o

            for f in self.forks:
                for k, _ in f[1:]:
                    joined[root(self.chain[k])] = root(self.chain[f[0][0]])
            for e in self.fork_links:  # a buffered branch joins its reader's chain as well
                joined[root(self.chain[e["dst"]])] = root(self.chain[self.forks[e["fork"]][0][0]])
            parts = {}
            for o, k in enumerate(sinks):
                parts.setdefault(root(o), []).append(units[k]["name"])
            if len(parts) > 1:
                raise GroupError("the chains ending at " + " and at ".join(
                    ", ".join(p) for p in parts.values()) + ": no fork joins them; a group's "
                    "chains share an input")
        # each unit's outer inputs as places in valid(c): a forked input at its first member's
        self.place, at, first = [], 0, {}
        for k, u in enumerate(units):
            mine = []
            for j in range(u["inputs"]):
                f = next((f for f in self.forks if (k, j) in f), None)
                if f is not None and f[0] != (k, j):
                    mine.append(first[f[0]])
                    continue
                if f is not None:
                    first[f[0]] = at
                mine.append(at)
                at += 1
            self.place.append(mine)
        self.n_valid = at

    def _check_forks(self):
        """Each fork: two or more members (its buffered links count), each a head's outer
        input, not a seed, of span 1, each input in one fork."""
        seen = set()
        for i, f in enumerate(self.forks):
            what = "fork " + ", ".join(f"{self.units[k]['name']}.{j}" for k, j in f)
            buffered = sum(1 for e in self.fork_links if e["fork"] == i)
            if len(f) + buffered < 2 or not f or len({k for k, _ in f}) < len(f):
                raise GroupError(f"{what}: a fork gives one input to two or more units")
            for k, j in f:
                u = self.units[k]
                if (k, j) in seen:
                    raise GroupError(f"{what}: {u['name']}.{j} is in another fork too")
                seen.add((k, j))
                if not 0 <= j < u["inputs"] or (u.get("seed") and j == u["inputs"] - 1):
                    raise GroupError(f"{what}: {u['name']} has no outer input {j} that is not "
                                     "its seed")
                if self.ins[k]:
                    raise GroupError(f"{what}: {u['name']} is fed by a link; a fork feeds "
                                     "chains' heads")
                if u["span"] != 1:
                    raise GroupError(f"{what}: {u['name']} has span {u['span']}; a forked "
                                     "input's units read it at span 1")

    def _check_fork_links(self):
        """Each buffered branch of a fork: a buffer of depth 1 or more into a unit after every
        member of its fork in the order (so the backward pass knows its firing), not a member."""
        pos = {k: i for i, k in enumerate(self.order)}
        for e in self.fork_links:
            members = [k for k, _ in self.forks[e["fork"]]]
            what = f"fork link to {e['to']}"
            if not isinstance(e["depth"], int) or e["depth"] < 1:
                raise GroupError(f"{what}: depth {e['depth']!r}; a fork's branch to a unit down "
                                 "a chain is a buffer of depth 1 or more")
            if e["dst"] in members or any(pos[e["dst"]] <= pos[k] for k in members):
                raise GroupError(f"{what}: it is not after the fork's units in the chain")

    def _check_banks(self):
        """A banked unit (rows > 1) is a sink; a unit holds with a bank or with hold_beats H,
        not both; its held inputs are outer inputs, not its seed, not forked."""
        forked = {x for f in self.forks for x in f}
        for k, u in enumerate(self.units):
            rows, hold = u.get("rows", 1), list(u.get("hold", ()))
            beats = u.get("hold_beats", 1)
            if not isinstance(rows, int) or rows < 1:
                raise GroupError(f"unit {u['name']}: rows {rows!r}; a bank has one row or more")
            if not isinstance(beats, int) or beats < 1 or (beats > 1 and rows > 1):
                raise GroupError(f"unit {u['name']}: hold_beats {beats!r}, rows {rows}; a unit "
                                 "without a bank holds for H >= 1 firings, a bank for its rows")
            if rows > 1 and self.outs[k]:
                raise GroupError(f"unit {u['name']}: a bank of {rows} rows gives {rows} results a "
                                 "job; it is a chain's sink, not linked on")
            for i in self.ins[k]:
                e = self.links[i]
                if e.get("hold") and (rows == 1 or e["depth"] < 1):
                    raise GroupError(f"link {e['from']} -> {u['name']}: held, but {u['name']} "
                                     f"has {rows} row(s) and the link depth {e['depth']}; a held "
                                     "link is a buffer into a bank")
            parts = u.get("seed_parts", 0)
            if (not isinstance(parts, int) or parts < 0
                    or (parts and (not u.get("seed") or rows > 1))
                    or (u.get("seed_ahead") and not parts)):  # fmt: skip
                raise GroupError(f"unit {u['name']}: seed_parts {parts!r}; a held seed is a "
                                 "seeded unit's, not a bank's, in one part or more, and only a "
                                 "held seed is loaded ahead")
            if u.get("drain") and (self.outs[k] or rows > 1):
                raise GroupError(f"unit {u['name']}: drain; a drained output is a chain's "
                                 "sink's, not a bank's")
            for j in hold:
                if rows == 1 and "hold_beats" not in u:
                    raise GroupError(f"unit {u['name']}: input {j} held, but it has neither a "
                                     "bank nor hold_beats; a hold counts the bank's rows or H")
                if not 0 <= j < u["inputs"] - (1 if u.get("seed") else 0) or (k, j) in forked:
                    raise GroupError(f"unit {u['name']}: input {j} held is not an outer input "
                                     "of its own (not its seed, not forked)")

    def _check_halos(self):
        """Each halo: on a unit of span 1 and no bank, at most one a unit, H >= 1, its source an
        outer input of its own (not its seed, not forked) or its one in-edge (not held)."""
        forked = {x for f in self.forks for x in f}
        seen = set()
        for h in self.halos:
            k, what = h["dst"], f"halo on {h['to']}"
            if k is None:
                raise GroupError(f"{what}: no unit {h['to']}")
            u = self.units[k]
            if k in seen:
                raise GroupError(f"{what}: a second halo; a unit takes one")
            seen.add(k)
            if not isinstance(h["held"], int) or h["held"] < 1:
                raise GroupError(f"{what}: held {h['held']!r}; a halo link holds 1 beat or more")
            if u["span"] != 1 or u.get("rows", 1) > 1:
                raise GroupError(f"{what}: span {u['span']}, rows {u.get('rows', 1)}; a halo's "
                                 "taps are wires read in its load's cycle, into a unit of span 1 "
                                 "and no bank")
            j = h["input"]
            if j == "link":
                if not self.ins[k] or self.links[self.ins[k][0]].get("hold"):
                    raise GroupError(f"{what}: fed by a link, but {u['name']} has no in-edge, "
                                     "or a held one")
            elif (not isinstance(j, int) or not 0 <= j < u["inputs"] - (1 if u.get("seed") else 0)
                  or (k, j) in forked):  # fmt: skip
                raise GroupError(f"{what}: input {j!r} is not an outer input of its own (not its "
                                 "seed, not forked), nor 'link'")

    def _topological(self):
        """The units in a topological order, each before its consumers (index order among
        those ready)."""
        need = [len(i) for i in self.ins]
        order, ready = [], [k for k, x in enumerate(need) if x == 0]
        while ready:
            k = ready.pop(0)
            order.append(k)
            for i in self.outs[k]:
                d = self.links[i]["dst"]
                need[d] -= 1
                if need[d] == 0:
                    ready.append(d)
        if len(order) != len(self.units):
            raise GroupError("the links form a cycle")
        return order

    def _per_output(self, x, what):
        """``x`` per output: a list as given, a scalar for one output."""
        if isinstance(x, (list, tuple)):
            if len(x) != len(self.outputs):
                raise GroupError(f"{what} {list(x)}: one per output, {len(self.outputs)}")
            return list(x)
        if len(self.outputs) > 1:
            raise GroupError(f"{what} {x}: a group of {len(self.outputs)} chains takes one per "
                             "output")
        return [x]

    def firings_per_run(self, jobs, job_beats):
        """Each unit's firings n_k in a run of ``jobs`` (per output with several chains), unit
        k a result every job_beats[k] firings."""
        jobs = self._per_output(jobs, "jobs")
        n = [0] * len(self.units)
        for k in reversed(self.order):
            if not self.outs[k]:
                n[k] = jobs[self.chain[k]] * job_beats[k]
                continue
            e = self.links[self.outs[k][0]]
            per = self.units[e["dst"]].get("rows", 1) if e.get("hold") else 1
            n[k] = n[e["dst"]] // per * job_beats[k]  # a held link: one result a bank row
        return n

    def run(self, jobs, job_beats, valid, ready, cycles, d_out=1, d_in=(), seed_jobs=None,
            drain=None):
        """Steps a run started in cycle 0 for ``cycles`` cycles: valid(c) the outer inputs'
        valids (a unit with outer inputs has its beat when all are 1), ready(c) the outer
        outputs' (a scalar for one output), ``d_out`` a scalar for all or one per output;
        valid(c) gives every unit's outer inputs in unit
        and port order, a seeded unit's seed last among its own, a forked input once, a sliced
        input's its reader's. ``d_in`` the outer inputs' pops per word in that order (missing:
        1). Rows of (valids, ready, per unit (fire, give), per link its occupancy, busy,
        class, notes) and the run's last cycle E (None when it does not end); ``sent`` per
        cycle per output whether a word went to its writer, ``took`` per sliced input, ``loads``
        per halo, ``pops`` per held seed, ``drains`` per drained output; ``seed_jobs`` each unit's
        SEED_JOBS (None: 1 each), ``drain`` each drained unit's parts this run (None: 1 each)."""
        n, links, outs = len(self.units), self.links, self.outputs
        jobs_o = self._per_output(jobs, "jobs")
        d_out = (self._per_output(d_out, "d_out") if isinstance(d_out, (list, tuple))
                 else [d_out] * len(outs))
        firings_per_run = self.firings_per_run(jobs_o, job_beats)
        fired, lane = [0] * n, [0] * n
        slots = [[False] * u["L"] for u in self.units]
        last = [None] * n
        occ = [0] * len(links)
        focc = [0] * len(self.fork_links)
        hl = [0] * len(self.halos)  # each halo's loads this run
        seed_jobs = [1] * n if seed_jobs is None else list(seed_jobs)
        seed_units = [k for k, u in enumerate(self.units) if u.get("seed_parts")]
        loads, part = [0] * n, [0] * n  # a held seed's loads made, its next load's parts popped
        swaps = [0] * n  # ahead: the loads swapped in
        total = [0] * n  # a held seed's loads this run
        drain = [1] * n if drain is None else list(drain)
        drain_units = [k for k, u in enumerate(self.units) if u.get("drain")]
        left = [0] * n  # a drained output's parts still in its register
        self.pops, self.drains = [], []
        rows, end = [], None
        empty = 0 in jobs_o or 0 in job_beats
        for k, u in enumerate(self.units):
            if job_beats[k] % u.get("rows", 1):
                raise GroupError(f"unit {u['name']}: T {job_beats[k]} is not a multiple of its "
                                 f"{u['rows']} rows")
        results = [0 if empty else firings_per_run[k] // job_beats[k] * self.units[k].get("rows", 1)
                   for k in outs]  # fmt: skip
        for k, u in enumerate(self.units):
            if u.get("seed_parts") and not empty:
                f = max(seed_jobs[k], 1)
                total[k] = -(-(firings_per_run[k] // job_beats[k]) // f)
        pushes, slice_ = [0] * len(outs), [0] * len(outs)
        self.sent = []
        # each place in valid(c): its first unit and whether it is that unit's seed
        port = [None] * self.n_valid
        for k, u in enumerate(self.units):
            for j, i in enumerate(self.place[k]):
                if port[i] is None:
                    port[i] = (k, "seed" if u.get("seed") and j == u["inputs"] - 1 else
                               "hold" if j in u.get("hold", ()) else
                               "halo" if any(h["dst"] == k and h["input"] == j
                                             for h in self.halos) else None)  # fmt: skip
        sliced = {i: d for i, d in enumerate(d_in) if d > 1}
        full, count = dict.fromkeys(sliced, False), dict.fromkeys(sliced, 0)
        self.took, self.loads = [], []
        # per halo its unit, its source's place in valid(c) (None: its in-edge), its N and H
        halo = [(h["dst"], None if h["input"] == "link" else self.place[h["dst"]][h["input"]],
                 firings_per_run[h["dst"]], h["held"]) for h in self.halos]
        for c in range(cycles):
            v, r = valid(c), ready(c)
            r_o = self._per_output(r, "ready")
            busy = c >= 1 and not empty and (end is None or c <= end)
            if not busy:
                rows.append((v, r, [(0, 0)] * n, list(occ) + list(focc), 0, "-", "idle"))
                self.pops.append([0] * len(seed_units))
                self.drains.append([0] * len(drain_units))
                self.sent.append([0] * len(outs))
                self.took.append([0] * len(sliced))
                self.loads.append([0] * len(self.halos))
                continue
            sending = [slice_[o] == d_out[o] - 1 or pushes[o] + 1 == results[o]
                       for o in range(len(outs))]
            seen = [int(full[i]) if i in sliced else x for i, x in enumerate(v)]
            ins, seeds = [], []
            # NB (D211): a halo's source is needed by its unit's firing only while the source
            # has beats left (load i < N); in the flush the halo loads zeros
            src = {}
            for (k, at, nk, _), i in zip(halo, hl):
                if at is not None:
                    src[k] = (at, bool(seen[at]) or i >= nk)
            for k, (u, places) in enumerate(zip(self.units, self.place)):
                mine = [(src[k][1] if k in src and i == src[k][0] else seen[i]) for i in places]
                seeds.append(mine.pop() if u.get("seed") else 1)
                taking = fired[k] % self.period(k) == 0  # NB (D227): a held input's beat
                ins.append(all(x for j, x in enumerate(mine)
                               if j not in u.get("hold", ()) or taking))  # fmt: skip
            loading = [False] * n
            for k, u in enumerate(self.units):  # a job's first beats (a row's each) wait for
                first = fired[k] % job_beats[k] < u.get("rows", 1)  # their seed
                # NB (D226): a held seed's job fires from its register once its load is in
                loading[k] = bool(u.get("seed_parts")) and first and (
                    loads[k] <= fired[k] // job_beats[k] // max(seed_jobs[k], 1))
                there = not loading[k] if u.get("seed_parts") else bool(seeds[k])
                ins[k] = ins[k] and (not u.get("seed") or not first or there)
            # NB (D189): a forked input's members fire together; one that would fire waits
            # while another cannot, so the cycle is decided again with it blocked
            blocked = set()
            while True:
                step = self._decide(c, ins, blocked, fired, lane, slots, last, occ,
                                    firings_per_run, job_beats, r_o, sending, focc, seen, hl,
                                    left)
                held = {k for f in self.forks if not all(step["fire"][k] for k, _ in f)
                        for k, _ in f if step["fire"][k]}
                # a fork with a buffered branch takes a beat only when the buffer has room
                for i, e in enumerate(self.fork_links):
                    f = self.forks[e["fork"]]
                    stuck = focc[i] >= e["depth"] and not step["fire"][e["dst"]]
                    if stuck and any(step["fire"][k] for k, _ in f):
                        held |= {k for k, _ in f}
                if not held:
                    break
                blocked |= held
            out, notes = [None] * n, list(step["notes"])
            # NB (D236): ahead, a load's first job's first firing swaps it in
            swap = [bool(u.get("seed_ahead")) and step["fire"][k]
                    and fired[k] % job_beats[k] == 0
                    and fired[k] // job_beats[k] % max(seed_jobs[k], 1) == 0
                    for k, u in enumerate(self.units)]  # fmt: skip
            # NB (D226): a held seed's load pops a part a cycle, before the job it seeds;
            # NB (D236): ahead, whenever the next register is free and loads are left
            seed_pop = [(bool(seeds[k]) and loads[k] < total[k]
                         and loads[k] == swaps[k] + int(swap[k]))
                        if u.get("seed_ahead") else
                        (loading[k] and fired[k] < firings_per_run[k] and bool(seeds[k]))
                        for k, u in enumerate(self.units)]  # fmt: skip
            for k in seed_units:
                if swap[k]:
                    notes.append(f"{self.units[k]['name']} swaps in load {swaps[k]}")
                    swaps[k] += 1
                if seed_pop[k]:
                    notes.append(f"{self.units[k]['name']} pops part {part[k]} of load "
                                 f"{loads[k]}")
                    part[k] += 1
                    if part[k] == self.units[k]["seed_parts"]:
                        part[k], loads[k] = 0, loads[k] + 1
            self.pops.append([int(seed_pop[k]) for k in seed_units])
            # NB (D237): a push loads the drain register, each part sent empties one
            sent_part = step["drain"]
            for k in drain_units:
                if sent_part[k]:
                    notes.append(f"{self.units[k]['name']} drains part "
                                 f"{drain[k] - left[k]}")
                left[k] = drain[k] if step["push"][k] else left[k] - int(sent_part[k])
            self.drains.append([int(sent_part[k]) for k in drain_units])
            for k in reversed(self.order):
                u = self.units[k]
                fire, push, read = step["fire"][k], step["push"][k], step["read"][k]
                if not step["frozen"][k] and u["L"] > 0:
                    slots[k] = [step["gives"][k] and fire] + slots[k][:-1]
                if fire:
                    fired[k] += 1
                    last[k] = c
                    lane[k] = 0
                elif read:
                    lane[k] += 1
                out[k] = (int(fire), int(push))
                if push and k in outs:
                    o = outs.index(k)
                    pushes[o] += 1
                    slice_[o] = 0 if sending[o] else slice_[o] + 1
            fires, seeded, takes = step["fire"], step["seeded"], step["takes"]
            pops = {}  # per halo's unit: its source popped
            for x, (k, _, nk, held) in enumerate(halo):
                load = step["fills"][x] or fires[k]
                pops[k] = load and hl[x] < nk
                if load:
                    notes.append(f"{self.units[k]['name']}'s halo "
                                 + ("fills" if hl[x] < held else "loads" if hl[x] < nk
                                    else "flushes"))
                hl[x] += load
            self.loads.append([int(step["fills"][x] or fires[k]) for x, (k, *_) in enumerate(halo)])
            # NB (D180): a slicer pops on its unit's firing (a seed's on its take); it takes the
            # reader's word when empty or on its last pop, so the word shows the next cycle
            took = []
            for i, d in sliced.items():
                k, kind = port[i]
                pop = (pops[k] if kind == "halo" else
                       {"seed": seeded, "hold": takes}.get(kind, fires)[k])
                last_pop = pop and count[i] == d - 1
                take = bool(v[i]) and (not full[i] or last_pop)
                if last_pop:
                    full[i] = False
                elif pop:
                    count[i] += 1
                if take:
                    full[i], count[i] = True, 0
                    notes.append(f"input {i} takes a word")
                took.append(int(take))
            self.took.append(took)
            for i, e in enumerate(links):
                if e["depth"]:
                    taken = (step["takes"][e["dst"]] if e.get("hold") else
                             pops[e["dst"]] if self._halo_edge(i) else out[e["dst"]][0])
                    occ[i] += out[e["src"]][1] - int(taken)
            for i, e in enumerate(self.fork_links):
                head = self.forks[e["fork"]][0][0]
                focc[i] += int(step["fire"][head]) - int(step["fire"][e["dst"]])
            cls = ("stall_out" if any(step["frozen"][k] for k in outs) or step["drain_held"] else
                   "busy" if step["busy"] or any(seed_pop) else "stall_in" if step["waits"]
                   else "flush")
            done = (all(fired[k] == firings_per_run[k] and not any(slots[k]) and not left[k]
                        for k in range(n))
                    and not any(occ) and not any(focc)
                    and all(i == nk + held for i, (_, _, nk, held) in zip(hl, halo)))
            if done:
                end = c
            self.sent.append([int(out[k][1] and sending[o]) for o, k in enumerate(outs)])
            rows.append((v, r, out, list(occ) + list(focc), 1, cls,
                         "; ".join(reversed(notes)) or cls))
        return rows, end

    def period(self, k):
        """Unit k's firings a held beat is kept: its bank's rows, else its hold_beats H, else
        1."""
        u = self.units[k]
        return u.get("rows", 1) if u.get("rows", 1) > 1 else u.get("hold_beats", 1)

    def _halo_edge(self, i):
        """Whether link i feeds a halo's first tap."""
        return any(h["input"] == "link" and self.ins[h["dst"]] == [i] for h in self.halos)

    def _decide(self, c, ins, blocked, fired, lane, slots, last, occ, firings_per_run,
                job_beats, ready, sending, focc=(), seen=(), hl=(), dleft=None):
        """One cycle's choices, changing no state: the forward pass (what each unit offers)
        and the backward pass (room, frozen, fire, push, read), the units in ``blocked`` not
        firing; per halo whether it fills (a load with no firing)."""
        n, links, outs = len(self.units), self.links, self.outputs
        avail, wants, wfire, gives, head, offer = ([None] * n for _ in range(6))
        # NB (D211): per halo's unit, whether it fills (load < H) and has source beats left
        filling, left = {}, {}
        for h, i in zip(self.halos, hl):
            filling[h["dst"]] = i < h["held"]
            left[h["dst"]] = i < firings_per_run[h["dst"]]
        fills = [False] * len(self.halos)
        fill_waits = False
        for k in self.order:
            u = self.units[k]
            taking = fired[k] % self.period(k) == 0

            def beat(i):  # in-edge i offers a beat
                return (offer[links[i]["src"]] if links[i]["depth"] == 0
                        else occ[i] > 0 or (links[i].get("hold") and not taking))

            avail[k] = (ins[k]
                        and all(beat(i) or (self._halo_edge(i) and not left[k])
                                for i in self.ins[k])
                        and all(focc[i] > 0 for i, e in enumerate(self.fork_links)
                                if e["dst"] == k))  # fmt: skip
            ii_ok = last[k] is None or c >= last[k] + u["ii"]
            wants[k] = (fired[k] < firings_per_run[k] and ii_ok and k not in blocked
                        and not filling.get(k))
            for x, h in enumerate(self.halos):  # a fill load: the source's beat, no room
                if h["dst"] == k and filling[k]:
                    there = (any(beat(i) for i in self.ins[k]) if h["input"] == "link"
                             else bool(seen[self.place[k][h["input"]]]))
                    fills[x] = there or not left[k]
                    fill_waits = fill_waits or (h["input"] != "link" and not fills[x])
            wfire[k] = wants[k] and avail[k] and (u["span"] == 1 or lane[k] == u["span"] - 1)
            rows = u.get("rows", 1)  # NB (D191): a bank gives on a job's last ROWS firings
            gives[k] = wfire[k] and fired[k] % job_beats[k] >= job_beats[k] - rows
            head[k] = u["L"] > 0 and slots[k][-1]
            offer[k] = head[k] if u["L"] > 0 else gives[k]
        notes = []
        busy_cls, waits = any(fills), fill_waits
        frozen, fires, seeded, takes = [False] * n, [False] * n, [False] * n, [False] * n
        pushes, reads = [False] * n, [False] * n
        drains, drain_held = [False] * n, False
        for k in reversed(self.order):
            u = self.units[k]
            mine = ready[outs.index(k)] or not sending[outs.index(k)] if k in outs else True
            if u.get("drain"):  # NB (D237): a part sent while ready; a push when it is free
                ok = bool(ready[outs.index(k)])
                drains[k] = dleft[k] > 0 and ok
                mine = dleft[k] == 0 or (dleft[k] == 1 and drains[k])
                busy_cls = busy_cls or drains[k]
                drain_held = drain_held or (dleft[k] > 0 and not ok)

            def taken(i):  # out-edge i's consumer takes its beat: a firing, a held take, a
                d = links[i]["dst"]  # halo's pop (a fill load or a firing, with source left)
                if links[i].get("hold"):
                    return takes[d]
                if self._halo_edge(i):
                    x = next(x for x, h in enumerate(self.halos) if h["dst"] == d)
                    return (fills[x] or fires[d]) and left[d]
                return fires[d]

            room = mine and all(taken(i) if links[i]["depth"] == 0
                                else occ[i] < links[i]["depth"] or taken(i)
                                for i in self.outs[k])
            frozen[k] = (head[k] if u["L"] > 0 else gives[k]) and not room
            fire = push = read = False
            if not frozen[k]:
                fire = wfire[k]
                push = head[k] if u["L"] > 0 else gives[k]
                read = wants[k] and avail[k]
                gap = last[k] is not None and c < last[k] + u["ii"]
                busy_cls = busy_cls or fire or read or gap
                waits = waits or (wants[k] and not ins[k])
            else:
                notes.append(f"{u['name']} holds")
            if k in blocked and fired[k] < firings_per_run[k] and ins[k]:
                notes.append(f"{u['name']} waits for its fork")
            if read and not fire:
                notes.append(f"{u['name']} reads lane {lane[k]}")
            if fire:
                seed = u.get("seed") and fired[k] % job_beats[k] < u.get("rows", 1)
                held = bool(u.get("hold")) or any(links[i].get("hold") for i in self.ins[k])
                takes[k] = held and fired[k] % self.period(k) == 0
                notes.append(f"{u['name']} fires {fired[k]}" + (" (gives)" if gives[k] else "")
                             + (f", lane {lane[k]}" if u["span"] > 1 else "")
                             + (", takes its seed" if seed else ""))
                seeded[k] = bool(seed)
            if push:
                notes.append(f"{u['name']} pushes")
            fires[k], pushes[k], reads[k] = fire, push, read
        return {"fire": fires, "push": pushes, "read": reads, "frozen": frozen, "gives": gives,
                "seeded": seeded, "takes": takes, "notes": notes, "busy": busy_cls, "waits": waits,
                "fills": fills, "drain": drains, "drain_held": drain_held}
