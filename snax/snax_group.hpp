/*
 * Copyright 2026 KU Leuven.
 * Licensed under the Apache License, Version 2.0, see LICENSE for details.
 * SPDX-License-Identifier: Apache-2.0
 */

// SnaxGroupRule: the control model of one group of an accelerator, snax-forge's
// control rule: the `<tag>_<group>_ctrl` of its
// Chisel, which drives the group's datapaths (snax_datapath.hpp) with their
// enables, every cycle. Plain C++, so the component (snax_group.cpp) and the
// standalone tests (tests/snax/unit/, tests/snax/shell/, tests/snax/group/,
// the first two with one unit and no links) run the same code, as
// snax_sparse_arb.hpp. Its Python twin is snax_group_rule.py (GroupRule),
// which writes the group cases: a change to the rule changes both.
//
// A group is a graph of units and links: a link is an edge from one unit's
// output to an input of another (Link: from, to, to_input, depth; depth 0 a
// wire, >= 1 a buffer of D beats, a LinkBuffer). Each unit has its latency L,
// its II, its span (the cycles it reads one input beat in place,
// SerialAccumulate's lanes) and, per run, its T: a result every T-th firing
// (a fold's JOB_BEATS or params.T; 1 for a unit without a fold). Each unit's
// outer inputs, if any, come from the streamer. A group is one or more
// chains, each the units whose links lead to a sink, the unit without an
// out-edge, which owns one outer output. A unit may take links on several
// of its inputs (a join, one link an input): its input has a beat when every
// one offers, and each producer gives one result a firing of it, so a chain
// is a tree of links ending at its sink; branches into a join behind one fork
// fire alike (LOWER checks it), one with a shorter latency waiting, frozen,
// for the other. configure() refuses a unit with two out-edges (a fork of
// links), two links into one input, a cycle, and chains no fork joins.
// Chains meet only at a forked outer input, one
// reader's for the heads of several chains (each of span 1): its beat is
// taken only when every one of them fires, so a head that would fire waits
// while another cannot (step() decides the cycle again with it blocked, as
// snax_group_rule.py does).
//
// A run: a start offered in cycle s carries a JOBS per output (each chain's)
// and each unit's T; unit k fires n_k times, JOBS * T for a sink, n_succ * T_k
// for a unit before it (each firing of its consumer takes one of its
// results): over a chain, its JOBS * prod T_v over k and every unit after
// it. It is taken only when the group is idle in s and no number is 0 (a
// JOBS 0 or any T 0 is the empty run, which the shell ends without the
// group: here it is ignored, busy stays 0); a start while busy is refused. The group is busy from s + 1 to the
// run's last cycle E, when every unit has fired its n and nothing is in
// flight. step() is called once per busy cycle with, per unit, whether its
// outer inputs all have a beat and whether its outer output has room (true for
// a unit without one).
//
// A seeded fold (TreeAccumulate, SerialAccumulate, or a Mac) has
// one more outer input, its seed, one beat per job: its input has a beat when its other
// inputs have one and, on its job's first beat (d = 0), its seed has one
// (fire = a.valid and (not first or seed.valid)); the seed is taken with the
// job's first firing (seed.ready = fire and first, UnitStep::seed). A seed
// missing when wanted is stall_in, as a missing outer beat.
//
// A held seed (UnitCfg::seed_parts P > 0) is a register of the seed's
// beat, filled from the seed's port in P parts, one a beat (UnitStep::pop and
// part), and kept for SEED_JOBS F jobs (from the start): at a job's first beat
// whose job (firings / T, from 0 each run) is a multiple of F, the unit first
// pops the P parts, one a cycle while the seed has a beat, then fires the job
// from the register in a later cycle; every other job fires from the register
// with no pop. No prefetch: the pops start only once the unit is at that
// job's first beat with firings left, so a load adds P cycles. A pop is busy;
// a part missing when wanted is stall_in. A held seed is never a bank's.
//
// A held seed loaded ahead (UnitCfg::seed_ahead) has a second register, the
// next load's: its parts are popped while the register is free, one a cycle
// while the seed has a beat and the run has loads left, so load 0 from the
// start and each later one during the jobs before it; the register is free
// once its load is swapped in, in that swap's cycle too (the swap reads the
// parts before the pop's write). A load is swapped in (UnitStep::swap) by its
// first job's first firing, which waits until the load is whole (stall_in
// while its parts are missing), so only the run's first load costs P cycles
// before a firing and a job of fewer beats than P waits for the rest.
//
// A drained output (UnitCfg::drain, a chain's sink without a bank) goes
// through a register of the result's beat: a push loads it, and it leaves in
// P parts (the run's drain[k], by the output's type) one a cycle while the
// writer has room (UnitStep::drain, dpart), from the cycle after the push. The
// unit has room for a push only when the register is empty or its last part
// leaves in that cycle, so a job that ends before the previous drain is out
// waits (stall_out); a part sent is busy, a part held for the writer stall_out,
// and the run ends once the register is empty, so its last drain adds P cycles.
//
// A bank, a unit of rows R > 1 (a Mac's, a chain's sink), keeps R
// rows of sums, one a firing in turn: its row is d mod ROWS, ROWS (at most R,
// from its CSR at the start) the rows a run uses, T a multiple of it. first =
// [d < ROWS] (a seed taken on each), and it gives on its job's last ROWS
// firings (d >= T - ROWS), so a job gives ROWS results. Its held
// inputs (a broadcast read once a row and kept) count only on a row's first
// firing (d mod ROWS = 0): outer_ok also needs holds[k] there, and the firing
// takes them (UnitStep::take); on its other firings the unit uses the beat it
// kept. A carried seed is any seed to the rule; the component gives its
// datapath 0 in its place while the job (UnitStep::job) is below CARRY.
// A held link (Link::hold, a buffer into a bank) is the same: its beat is
// needed and taken (popped into the unit's hold register) on a row's first
// firing only, so the bank takes one result of its producer every ROWS
// firings (n_producer = n_bank / ROWS * T_producer).
//
// A unit without a bank may hold too (UnitCfg::hold_beats): its held inputs
// count, and are taken, where its firings mod H = 0, H its HOLD_BEATS from
// the start (hold[k]), and kept for H firings, as a bank's for its rows. It
// stays a unit of one row: no sink, a result a firing as before; no held
// link goes into it.
//
// A fork's buffered branch (ForkLink) gives the fork's beat to a unit further
// down a chain, after every unit of the fork, through a ring of D >= 1 beats:
// the beat is taken when every unit of the fork fires and the buffer has room
// (occupancy < D, or its consumer pops one this cycle), each taken beat loads
// one entry, and the consumer's input has a beat while the buffer holds one,
// popped on each of its firings. A fork may then have one unit, and the
// branch joins its consumer's chain to the fork's, as a unit of it does. A buffer
// shallower than the beats the consumer waits through never ends the run
// (LOWER refuses it).
//
// Per unit: its job_beats_counter d (its firings mod T, here derived
// from its firings; first = [d = 0], it gives a result on firings with d =
// T - 1; the Chisel keeps it as a counter, and counts each unit's results in
// nested counters, never against n_k; the RTL counts the same
// way, so a change here must match the Chisel), an L-deep pipeline that stalls
// as a whole when its head cannot be pushed, at most one firing per II (the
// II counts cycles from the unit's last firing; a stall does not restart it,
// and it carries over to the next run), and a lane counter when span > 1. A
// unit wants to fire while it has firings left and its II allows. Its input
// has a beat when each of its outer inputs has one and each in-edge offers
// one: a wire offers what its producer presents this cycle (its pipeline's
// head, or with L = 0 a firing that gives a result), a buffer its oldest beat
// (occupancy > 0: a beat written in an earlier cycle). A unit reads its
// input in each cycle it wants to, its input has a beat and it is not frozen,
// at every span: one of span S reads lane l of the beat in place (the lane
// counter) and fires (takes the beat) on lane S - 1, so its throughput is one
// beat per max(II, S); at span 1 the read is its firing. A
// result from a firing in t is pushed in t + L when nothing stalls. A unit
// has room when its outer output (if it owns it) has room and each out-edge
// takes: a wire when its consumer fires, a buffer when occupancy < D or its
// consumer fires. So at depth 0 a unit holds its result until its reader
// takes it, at span S its last lane. With L = 0 a firing that gives a result
// with no room is a stall (L = 0, II 1 is lockstep). A firing enters slot 0
// in the cycle the head is pushed: with L = 1 and II 1 the next input is
// taken as a result leaves. A wire chain is one nest with L = sum L_k, plus
// one enable per stage: fire_{k+1}(c) = fire_k(c - L_k) and gives_k(c - L_k).
//
// The cycle is decided in two passes over the units in a topological order:
// forward, what each unit offers on its output whatever its room, so each
// unit knows whether its input has a beat (avail_k = inputs_k and the offer
// of every in-edge); backward, in reverse order, its room (room_k =
// outer_room_k and the take of every out-edge), whether it is frozen (its
// head, or with L = 0 a giving firing, has no room), fires and reads. Then
// each buffer's occupancy: + 1 on a load (its producer's push), - 1 on a take
// (its consumer's firing), its write and read slots a ring.
//
// Each busy cycle is one class, judged at the units owning the outer
// outputs, in this order: stall_out (one has a result and no room: it is frozen) >
// busy (any unit fires or reads, or is in its II gap) > stall_in (a unit with
// outer inputs wants to fire and one of them has no beat) > flush (results in
// flight, beats in a buffer or a fork link: accel.py's idle). busy + stall_in + stall_out +
// flush is the run's busy cycles, E - s, E the cycle the last chain ends;
// the run line's firings are the head's (the first unit in the topological
// order).
//
// A halo (Halo) gives one stream's beats to a unit's window
// taps through a HaloLink of H beats: its source is the unit's outer input
// `input` (its reader's, or its slicer's) or, with input -1, its one in-edge.
// The link loads N + H times a run, N the unit's firings: load i pops the
// source when i < N (else it loads zeros, the flush) and fires the unit when
// i >= H (else it only fills). A fill load needs the source's beat (none in
// the flush) and no room; a firing load is the unit's firing, which needs the
// source's beat only while i < N. A link source's beat is popped by the load,
// not the firing, so a wire's producer gives when the halo loads, and a
// buffer's take is the load's pop. A fill load is busy; a fill waiting for an
// outer source is stall_in. The halo's source valid comes apart from the
// unit's inputs (step()'s halo_inputs); the unit is of span 1 and no bank.
//
// SnaxPacker: the outer output's packer, when its d_out results fill one 64-bit
// word (a one-lane int32 fold at d_out 2, int16 at 4, int8 at 8), placed
// between the owning unit and its writer as the Chisel's FifoPacker. A run clears
// its slice pointer; each push puts the result's low 64 / d_out bits at the
// slice; the word goes to the writer when the slice is d_out - 1 (full) or the
// push is the run's last, the slices above it zero, and the pointer clears. Only
// such a sending push needs the writer: room(ready, last) is the unit's outer
// room, true on a filling push, so no cycle is added and only the writer's
// beats drop by d_out. last is the run's last result, from the count of pushes
// (pushes == results - 1), never from this cycle's push, so room does not
// depend on itself. At d_out 1 every push sends, unchanged.
//
// SnaxSlicer: an outer input's slicer, when its lanes W are fewer than a
// word's elements and divide them (int32 W = 1; int16 W = 1, 2; int8 W = 1,
// 2, 4), placed between the reader and the unit as the Chisel's
// FifoSlicer, the packer's mirror. It holds one 64-bit word and gives d_in =
// elements / W pops of it, low slice first, each slice W lanes in the low
// bits of the unit's beat. The unit sees full, not the reader's valid; a
// firing (a seed input: the firing that takes the seed) pops the slice at
// count, the d_in-th empties it. It takes the reader's word when it is empty
// or on its last pop, judged on its state before the cycle's pop, and only in
// busy cycles, so the word shows the cycle after (the RTL's registered
// output). A run's start drops what it holds.
//
// SnaxRetyper: a port of several types over its tasks (accelerator.json's
// dtypes, widest first), between its streamer and its unit, which is built at
// the widest type and always works on its beat. Per type t (width w_t) a map
// gives each (copy, lane) its element pos_t(c, l) of the beat (a copied
// unit's beat map of that type, else lane l), element e being bits
// [e * w_t, (e + 1) * w_t) of the beat's words. The widest type's beat is the
// port's words; a narrower type's the first ceil(elements * w_t / 64) of them.
// With the task's type t (its <PORT>_TYPE, constant through a run): t = 0
// passes the beat unchanged; an input's t > 0 makes the unit's beat from the
// streamer's, element pos_0(c, l) the element pos_t(c, l) sign- or
// zero-extended, every other element 0 (widen); an output's makes the
// writer's beat from the unit's, element pos_t(c, l) the low w_t bits of
// element pos_0(c, l), the words past the type's own 0 (narrow). No register
// and no cycle of its own: wires, as snax_broadcast.
//
// snax_broadcast: a broadcast input's wires, on an input of a datapath
// whose lanes compute on their own (SimdLanes, Mac): its reader, or its slicer
// sized by one lane (d_in = 64 / width), gives one lane a beat, and each of the
// unit's W lanes takes that lane, in the unit's words of its type. No register
// and no cycle of its own, so the rule does not see it; a linked port is one
// only when held, its one-lane beat taken into the hold register first.

#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "snax_datapath.hpp"
#include "snax_run_span.hpp"


// The classes by name, as a run line and the class lines give them
static const char *const snax_group_class_names[] = {"busy", "stall_in", "stall_out", "flush"};


class SnaxGroupRule
{
public:
    enum Class { BUSY, STALL_IN, STALL_OUT, FLUSH, NB_CLASSES };
    enum Start { TAKEN, IGNORED, REFUSED };

    struct UnitCfg
    {
        int latency = 0;
        int ii = 1;
        int span = 1;
        bool seeded = false;    // one more outer input, its seed, taken once per job
        int rows = 1;           // a bank's rows R: ROWS at most R per run
        bool held = false;      // it has held inputs, taken on a row's first firing
        int seed_parts = 0;     // a held seed's parts P a load (0: not held, module doc)
        bool seed_ahead = false;    // a held seed's next load popped into a second register
        bool hold_beats = false;    // without a bank: held for H firings, its HOLD_BEATS
        bool drain = false;     // its outer output drained in parts from a register (module doc)
    };

    // An edge: unit from's output into input to_input of unit to (its index among the
    // unit's inputs, for the datapaths; the rule does not read it); held, a buffer into a
    // bank taken once a row (module doc)
    struct Link
    {
        int from = 0;
        int to = 0;
        int to_input = 0;
        int depth = 0;
        bool hold = false;
    };

    // A fork's buffered branch: fork's beat (its first unit's outer input from_input, for the
    // datapaths) through a buffer of depth >= 1 into input to_input of unit to (module doc)
    struct ForkLink
    {
        int fork = 0;
        int from_input = 0;
        int to = 0;
        int to_input = 0;
        int depth = 1;
    };

    // A halo on unit to: its source the unit's outer input `input` (among its own, in port
    // order; -1: its one in-edge), its link holding `held` beats (H); taps, the unit's inputs
    // (indices among all its inputs, for the datapaths; the rule does not read them) in tap
    // order, the first the source's (module doc)
    struct Halo
    {
        int to = 0;
        int input = -1;
        int held = 1;
        std::vector<int> taps;
    };

    // What one halo does in a busy cycle: its HaloLink's load; pop, the source's beat taken
    // (load i < N); zero, a flush load (zeros on its input); fill, a load with no firing
    struct HaloStep
    {
        bool load = false;
        bool pop = false;
        bool zero = false;
        bool fill = false;
    };

    // What one unit does in a busy cycle: its datapath's enables are fire,
    // first, read and lane (snax_datapath.hpp's SnaxEnables; en = fire for a
    // plain Mac's output register)
    struct UnitStep
    {
        bool fire = false;      // a beat taken from its input (the last lane's read at span > 1)
        bool gives = false;     // the firing gives a result (d = T - 1)
        bool push = false;      // a result given to the outer output or the link
        bool read = false;      // lane `lane` read in place (at span 1, the firing)
        int lane = 0;
        bool first = false;     // the beat fired or read is its job's first (d = 0)
        bool frozen = false;    // its head (or, L = 0, a giving firing) had no room
        bool seed = false;      // its seed taken (a seeded unit's fire on its job's first beat)
        bool take = false;      // its held inputs taken (a firing on a row's first beat)
        int row = 0;            // a bank's row of the beat fired or read: d mod ROWS
        uint32_t job = 0;       // the job of the beat fired or read in this run: firings / T
        bool pop = false;       // a held seed's part popped from its port into the register
        int part = 0;           // that part's index, 0 to P - 1
        bool swap = false;      // ahead: the next load's register becomes the seed (its firing)
        bool drain = false;     // a drained output's part sent to the writer
        int dpart = 0;          // that part's index, 0 to P - 1
    };

    // What one buffer does: its LinkBuffer's load, wslot, rslot (a wire's stays all 0)
    struct LinkStep
    {
        bool load = false;
        bool take = false;
        int wslot = 0;
        int rslot = 0;
        int occupancy = 0;      // after the cycle
    };

    struct Step
    {
        std::vector<UnitStep> units;
        std::vector<LinkStep> links;
        std::vector<LinkStep> fork_links;   // per fork link: a load the fork's taken beat
        std::vector<HaloStep> halos;        // per halo
        Class cls = FLUSH;
        bool end = false;       // the run's last cycle: idle from the next one
    };

    // The units, the links between them, the units owning the outer outputs (the chains'
    // sinks, in the order of the start's JOBS and their room; empty: the sinks in unit
    // order), the forks, each the units an outer input's one reader feeds, and the forks'
    // buffered branches, and the halos. Returns why the graph is refused, or "" (then the
    // rule is configured).
    std::string configure(const std::vector<UnitCfg> &units, const std::vector<Link> &links,
        const std::vector<int> &outputs = {}, const std::vector<std::vector<int>> &forks = {},
        const std::vector<ForkLink> &fork_links = {}, const std::vector<Halo> &halos = {})
    {
        size_t n = units.size();
        std::vector<std::vector<int>> ins(n), outs(n), fork_ins(n);
        std::vector<bool> holding(n, false);
        for (size_t i = 0; i < links.size(); i++)
        {
            const Link &e = links[i];
            if (e.from < 0 || e.from >= (int)n || e.to < 0 || e.to >= (int)n || e.depth < 0)
            {
                return "link " + std::to_string(i) + ": no such unit, or a depth below 0";
            }
            outs[e.from].push_back(i);
            ins[e.to].push_back(i);
            if (e.hold && (units[e.to].rows == 1 || e.depth < 1))
            {
                return "link " + std::to_string(i) + ": held, but unit " + std::to_string(e.to) +
                    " has " + std::to_string(units[e.to].rows) + " row(s) and the link depth " +
                    std::to_string(e.depth) + "; a held link is a buffer into a bank";
            }
            holding[e.to] = holding[e.to] || e.hold;
        }
        for (size_t i = 0; i < fork_links.size(); i++)
        {
            const ForkLink &e = fork_links[i];
            if (e.fork < 0 || e.fork >= (int)forks.size() || e.to < 0 || e.to >= (int)n ||
                e.depth < 1)
            {
                return "fork link " + std::to_string(i) + ": no such fork or unit, or a depth "
                    "below 1; a fork's branch to a unit down a chain is a buffer of depth 1 or "
                    "more";
            }
            fork_ins[e.to].push_back(i);
        }
        for (size_t k = 0; k < n; k++)
        {
            if (units[k].rows < 1 || (units[k].rows > 1 && !outs[k].empty()) ||
                (units[k].held && units[k].rows == 1 && !units[k].hold_beats) ||
                (units[k].hold_beats && units[k].rows > 1))
            {
                return "unit " + std::to_string(k) + ": rows " + std::to_string(units[k].rows) +
                    (units[k].held ? ", held inputs" : "") +
                    (units[k].hold_beats ? ", hold_beats" : "") + "; a bank has one row or more "
                    "and is a chain's sink, and a hold counts its rows or, without a bank, its "
                    "hold_beats";
            }
            if (units[k].seed_parts < 0 || (units[k].seed_parts > 0 &&
                (!units[k].seeded || units[k].rows > 1)) ||
                (units[k].seed_ahead && units[k].seed_parts < 1))
            {
                return "unit " + std::to_string(k) + ": seed_parts " +
                    std::to_string(units[k].seed_parts) + "; a held seed is a seeded unit's, "
                    "not a bank's, in one part or more, and only a held seed is loaded ahead";
            }
            if (units[k].drain && (!outs[k].empty() || units[k].rows > 1))
            {
                return "unit " + std::to_string(k) + ": drain; a drained output is a chain's "
                    "sink's, not a bank's";
            }
            if (outs[k].size() > 1)
            {
                return "unit " + std::to_string(k) + " has " + std::to_string(outs[k].size()) +
                    " out-edges (a fork of links): a unit gives its results to one link";
            }
            for (size_t a = 0; a < ins[k].size(); a++)
            {
                for (size_t b = a + 1; b < ins[k].size(); b++)
                {
                    if (links[ins[k][a]].to_input == links[ins[k][b]].to_input)
                    {
                        return "unit " + std::to_string(k) + ": two links into its input " +
                            std::to_string(links[ins[k][a]].to_input) + "; each input has one";
                    }
                }
            }
        }
        // Kahn's order, the lowest index first among the units ready
        std::vector<size_t> order, need(n);
        std::vector<size_t> ready;
        for (size_t k = 0; k < n; k++)
        {
            need[k] = ins[k].size();
            if (!need[k])
            {
                ready.push_back(k);
            }
        }
        for (size_t r = 0; r < ready.size(); r++)
        {
            size_t k = ready[r];
            order.push_back(k);
            for (int i : outs[k])
            {
                if (--need[links[i].to] == 0)
                {
                    ready.push_back(links[i].to);
                }
            }
        }
        if (order.size() != n)
        {
            return "the links form a cycle";
        }
        std::vector<int> sinks;
        for (size_t k = 0; k < n; k++)
        {
            if (outs[k].empty())
            {
                sinks.push_back(k);
            }
        }
        std::vector<int> mine = outputs.empty() ? sinks : outputs;
        std::vector<int> sorted = mine;
        std::sort(sorted.begin(), sorted.end());
        if (sorted != sinks)
        {
            return "the outer outputs' units: each chain's sink owns one, and only it";
        }
        // Each unit's chain: the output its path of links ends at (a join's producers all
        // end at its sink)
        std::vector<int> chain(n, 0);
        for (size_t o = 0; o < mine.size(); o++)
        {
            std::vector<int> todo = {mine[o]};
            while (!todo.empty())
            {
                int k = todo.back();
                todo.pop_back();
                chain[k] = o;
                for (int i : ins[k])
                {
                    todo.push_back(links[i].from);
                }
            }
        }
        // The forks: two or more heads of span 1 each; their chains joined
        std::vector<int> joined(mine.size());
        for (size_t o = 0; o < joined.size(); o++)
        {
            joined[o] = o;
        }
        auto root = [&](int o) {
            while (joined[o] != o)
            {
                o = joined[o];
            }
            return o;
        };
        std::vector<size_t> pos(n);
        for (size_t r = 0; r < n; r++)
        {
            pos[order[r]] = r;
        }
        for (size_t i = 0; i < forks.size(); i++)
        {
            const std::vector<int> &f = forks[i];
            std::vector<int> members = f;
            std::sort(members.begin(), members.end());
            size_t buffered = 0;
            for (const ForkLink &e : fork_links)
            {
                buffered += e.fork == (int)i;
            }
            if (f.empty() || f.size() + buffered < 2 ||
                std::unique(members.begin(), members.end()) != members.end())
            {
                return "a fork gives one input to two or more units";
            }
            for (int k : f)
            {
                if (k < 0 || k >= (int)n || !ins[k].empty() || units[k].span != 1)
                {
                    return "fork: unit " + std::to_string(k) + " is not a chain's head of span 1";
                }
                joined[root(chain[k])] = root(chain[f[0]]);
            }
        }
        // A fork's buffered branch joins its reader's chain as its fork's units do
        for (const ForkLink &e : fork_links)
        {
            joined[root(chain[e.to])] = root(chain[forks[e.fork][0]]);
        }
        // A fork link's consumer comes after every unit of its fork in the order, so the
        // backward pass knows its firing when it decides theirs
        for (size_t i = 0; i < fork_links.size(); i++)
        {
            const ForkLink &e = fork_links[i];
            for (int k : forks[e.fork])
            {
                if (pos[e.to] <= pos[k])
                {
                    return "fork link " + std::to_string(i) + ": unit " + std::to_string(e.to) +
                        " is not after the fork's units in the chain";
                }
            }
        }
        for (size_t o = 1; o < mine.size(); o++)
        {
            if (root(o) != root(0))
            {
                return "the chains ending at units " + std::to_string(mine[0]) + " and " +
                    std::to_string(mine[o]) + ": no fork joins them; a group's chains share an "
                    "input";
            }
        }
        // The halos: one a unit, on a unit of span 1 and no bank, H >= 1, fed by an outer
        // input of its own or its one in-edge, not held
        std::vector<int> halo_of(n, -1), halo_edge(links.size(), -1);
        for (size_t h = 0; h < halos.size(); h++)
        {
            const Halo &x = halos[h];
            std::string what = "halo " + std::to_string(h);
            if (x.to < 0 || x.to >= (int)n)
            {
                return what + ": no unit " + std::to_string(x.to);
            }
            if (halo_of[x.to] >= 0)
            {
                return what + ": a second halo on unit " + std::to_string(x.to) +
                    "; a unit takes one";
            }
            halo_of[x.to] = h;
            if (x.held < 1)
            {
                return what + ": held " + std::to_string(x.held) +
                    "; a halo link holds 1 beat or more";
            }
            if (units[x.to].span != 1 || units[x.to].rows != 1)
            {
                return what + ": unit " + std::to_string(x.to) + " has span " +
                    std::to_string(units[x.to].span) + ", rows " +
                    std::to_string(units[x.to].rows) +
                    "; a halo's taps are wires read in its load's cycle, into a unit of span 1 "
                    "and no bank";
            }
            if (x.input < -1)
            {
                return what + ": input " + std::to_string(x.input) + "; an outer input of its own, "
                    "or -1 for its in-edge";
            }
            if (x.input == -1)
            {
                if (ins[x.to].empty() || links[ins[x.to][0]].hold)
                {
                    return what + ": fed by a link, but unit " + std::to_string(x.to) +
                        " has no in-edge, or a held one";
                }
                halo_edge[ins[x.to][0]] = h;
            }
        }
        this->cfg = units;
        this->links = links;
        this->ins = ins;
        this->outs = outs;
        this->order = order;
        this->outputs = mine;
        this->chain = chain;
        this->forks = forks;
        this->fork_links = fork_links;
        this->fork_ins = fork_ins;
        this->holding = holding;
        this->halos = halos;
        this->halo_of = halo_of;
        this->halo_edge = halo_edge;
        this->hl.assign(halos.size(), 0);
        this->fills.assign(halos.size(), false);
        this->stepped.halos.assign(halos.size(), HaloStep());
        this->u.assign(n, UnitState());
        this->l.assign(links.size(), LinkState());
        this->fl.assign(fork_links.size(), LinkState());
        this->stepped.units.assign(n, UnitStep());
        this->stepped.links.assign(links.size(), LinkStep());
        this->stepped.fork_links.assign(fork_links.size(), LinkStep());
        for (std::vector<bool> *v : {&this->avail, &this->wants, &this->would_fire, &this->gives,
            &this->head, &this->offer, &this->outer_ok, &this->blocked, &this->loading})
        {
            v->assign(n, false);
        }
        this->reset();
        return "";
    }

    void reset()
    {
        this->span.reset();
        this->jobs.assign(this->outputs.size(), 0);
        this->job_beats.assign(this->cfg.size(), 1);
        this->rows.assign(this->cfg.size(), 1);
        this->seed_jobs.assign(this->cfg.size(), 1);
        this->drain.assign(this->cfg.size(), 0);
        this->hold.assign(this->cfg.size(), 1);
        this->firings_per_run.assign(this->cfg.size(), 0);
        for (size_t k = 0; k < this->u.size(); k++)
        {
            this->u[k] = UnitState();
            this->u[k].slots.assign(this->cfg[k].latency, false);
        }
        for (LinkState &ls : this->l)
        {
            ls = LinkState();
        }
        for (LinkState &ls : this->fl)
        {
            ls = LinkState();
        }
        std::fill(this->hl.begin(), this->hl.end(), 0);
        this->runs = 0;
        for (int c = 0; c < NB_CLASSES; c++)
        {
            this->classes[c] = 0;
        }
    }

    size_t nb_units() const { return this->cfg.size(); }

    // The units in topological order, the head first; the units owning the outer outputs, in
    // the start's order (the first: output_unit); each unit's output (its chain's index there)
    const std::vector<size_t> &topological() const { return this->order; }
    const std::vector<int> &output_units() const { return this->outputs; }
    size_t output_unit() const { return this->outputs[0]; }
    const std::vector<int> &chains() const { return this->chain; }
    const std::vector<Link> &edges() const { return this->links; }
    const std::vector<std::vector<int>> &fork_units() const { return this->forks; }
    const std::vector<ForkLink> &fork_edges() const { return this->fork_links; }
    const std::vector<Halo> &halo_links() const { return this->halos; }

    // Idle in cycle: no run, or the last one ended before it
    bool idle(int64_t cycle) const { return this->span.idle(cycle); }

    // Busy in cycle: from the cycle after the start to the run's last cycle
    bool busy(int64_t cycle) const { return this->span.busy(cycle); }

    // Each unit's firings in a run of jobs (one per output), unit k a result every
    // job_beats[k] firings, its bank's ROWS rows[k] (empty: its rows R): from each sink back,
    // each firing of a consumer takes one result of its producer, across a held link one a
    // ROWS firings
    std::vector<uint64_t> firings_for(const std::vector<uint32_t> &jobs,
        const std::vector<uint32_t> &job_beats, const std::vector<uint32_t> &rows = {}) const
    {
        std::vector<uint64_t> n(this->cfg.size(), 0);
        for (size_t r = this->order.size(); r-- > 0;)
        {
            size_t k = this->order[r];
            uint64_t next;
            if (this->outs[k].empty())
            {
                next = jobs[this->chain[k]];
            }
            else
            {
                const Link &e = this->links[this->outs[k][0]];
                uint32_t per = rows.empty() ? this->cfg[e.to].rows : rows[e.to];
                next = n[e.to] / (e.hold ? per : 1);
            }
            n[k] = next * job_beats[k];
        }
        return n;
    }

    // A start of jobs (one per output, in output_units' order), unit k a result every
    // job_beats[k] firings, its bank's ROWS rows[k] (empty: 1 each), its HOLD_BEATS hold[k]
    // (empty: 1 each), its held seed's SEED_JOBS seed_jobs[k] (empty: 1 each), its drained
    // output's parts drain[k] at the run's type (empty: none), offered in cycle; the caller
    // keeps every n_k within 32 bits, each ROWS from 1 to its rows, dividing its T, each
    // HOLD_BEATS and SEED_JOBS 1 or more, and a drained unit's parts 1 or more
    Start start(int64_t cycle, const std::vector<uint32_t> &jobs,
        const std::vector<uint32_t> &job_beats, const std::vector<uint32_t> &rows = {},
        const std::vector<uint32_t> &hold = {}, const std::vector<uint32_t> &seed_jobs = {},
        const std::vector<uint32_t> &drain = {})
    {
        if (!this->idle(cycle))
        {
            return REFUSED;
        }
        bool empty = false;
        for (uint32_t x : jobs)
        {
            empty = empty || x == 0;
        }
        for (uint32_t x : job_beats)
        {
            empty = empty || x == 0;
        }
        if (empty)
        {
            return IGNORED;
        }
        this->span.start(cycle);
        this->jobs = jobs;
        this->job_beats = job_beats;
        this->rows = rows.empty() ? std::vector<uint32_t>(this->cfg.size(), 1) : rows;
        this->hold = hold.empty() ? std::vector<uint32_t>(this->cfg.size(), 1) : hold;
        this->seed_jobs = seed_jobs.empty() ? std::vector<uint32_t>(this->cfg.size(), 1)
            : seed_jobs;
        this->drain = drain.empty() ? std::vector<uint32_t>(this->cfg.size(), 0) : drain;
        std::vector<uint64_t> n = this->firings_for(jobs, job_beats, this->rows);
        for (size_t k = 0; k < n.size(); k++)
        {
            this->firings_per_run[k] = (uint32_t)n[k];
            this->u[k].firings = 0;
            this->u[k].lane = 0;
            this->u[k].seed_loads = 0;
            this->u[k].seed_swaps = 0;
            this->u[k].seed_part = 0;
            this->u[k].drain_left = 0;
            // a held seed's loads this run: one every SEED_JOBS jobs, the last maybe short
            uint32_t f = std::max<uint32_t>(this->seed_jobs[k], 1);
            uint64_t run_jobs = job_beats[k] ? n[k] / job_beats[k] : 0;
            this->u[k].seed_total = this->cfg[k].seed_parts ? (uint32_t)((run_jobs + f - 1) / f)
                : 0;
        }
        std::fill(this->hl.begin(), this->hl.end(), 0);
        for (int c = 0; c < NB_CLASSES; c++)
        {
            this->classes[c] = 0;
        }
        return TAKEN;
    }

    // A start of one chain's jobs
    Start start(int64_t cycle, uint32_t jobs, const std::vector<uint32_t> &job_beats)
    {
        return this->start(cycle, std::vector<uint32_t>(this->outputs.size(), jobs), job_beats);
    }

    // One busy cycle: inputs[k], every outer input of unit k but its seed has
    // a beat (true for a unit without one; a forked input's for each of its
    // units); outer_room[k], unit k's outer output has room (true for a unit
    // without one); seeds[k], a seeded unit's seed has a beat (any value for
    // one not seeded). The step is valid until the next call.
    const Step &step(int64_t cycle, const std::vector<bool> &inputs,
        const std::vector<bool> &outer_room)
    {
        this->no_seeds.assign(this->cfg.size(), true);
        return this->step(cycle, inputs, this->no_seeds, outer_room);
    }

    const Step &step(int64_t cycle, const std::vector<bool> &inputs,
        const std::vector<bool> &seeds, const std::vector<bool> &outer_room)
    {
        this->no_holds.assign(this->cfg.size(), true);
        return this->step(cycle, inputs, seeds, this->no_holds, outer_room);
    }

    // holds[k], a unit's held inputs have a beat (any value for one without); its other
    // outer inputs are in inputs[k]
    const Step &step(int64_t cycle, const std::vector<bool> &inputs,
        const std::vector<bool> &seeds, const std::vector<bool> &holds,
        const std::vector<bool> &outer_room)
    {
        this->no_halos.assign(this->halos.size(), true);
        return this->step(cycle, inputs, seeds, holds, this->no_halos, outer_room);
    }

    // halo_inputs[h], halo h's outer source has a beat (any value for a link source); the
    // unit's other outer inputs are in inputs[k], without it
    const Step &step(int64_t cycle, const std::vector<bool> &inputs,
        const std::vector<bool> &seeds, const std::vector<bool> &holds,
        const std::vector<bool> &halo_inputs, const std::vector<bool> &outer_room)
    {
        size_t n = this->cfg.size();
        this->halo_in = &halo_inputs;
        Step &s = this->stepped;
        bool busy = false, waits = false, drain_held = false;
        // NB (D189): a forked input's units fire together; one that would fire waits while
        // another cannot, so the cycle is decided again with it blocked
        std::fill(this->blocked.begin(), this->blocked.end(), false);
        while (true)
        {
            this->decide(cycle, inputs, seeds, holds, outer_room, &busy, &waits, &drain_held);
            bool held = false;
            for (const std::vector<int> &f : this->forks)
            {
                bool all = true;
                for (int k : f)
                {
                    all = all && s.units[k].fire;
                }
                for (int k : f)
                {
                    if (!all && s.units[k].fire)
                    {
                        this->blocked[k] = true;
                        held = true;
                    }
                }
            }
            // NB (D196): a fork with a buffered branch takes a beat only when the buffer has
            // room (occupancy < D, or its consumer pops one this cycle)
            for (size_t i = 0; i < this->fork_links.size(); i++)
            {
                const ForkLink &e = this->fork_links[i];
                bool stuck = this->fl[i].occupancy >= e.depth && !s.units[e.to].fire;
                bool any = false;
                for (int k : this->forks[e.fork])
                {
                    any = any || s.units[k].fire;
                }
                for (int k : this->forks[e.fork])
                {
                    if (stuck && any)
                    {
                        this->blocked[k] = true;
                        held = true;
                    }
                }
            }
            if (!held)
            {
                break;
            }
        }

        // The units' state: the pipeline advances unless frozen, a firing counts
        for (size_t k = 0; k < n; k++)
        {
            const UnitCfg &c = this->cfg[k];
            UnitState &us = this->u[k];
            const UnitStep &st = s.units[k];
            if (!st.frozen)
            {
                for (int i = c.latency - 1; i > 0; i--)
                {
                    us.slots[i] = us.slots[i - 1];
                }
                if (c.latency > 0)
                {
                    us.slots[0] = st.gives;
                }
            }
            if (st.pop && ++us.seed_part == c.seed_parts)
            {
                us.seed_part = 0;
                us.seed_loads++;
            }
            us.seed_swaps += st.swap;
            // NB (D237): a push loads the drain register, each part sent empties one
            if (c.drain)
            {
                us.drain_left = st.push ? this->drain[k] : us.drain_left - st.drain;
            }
            if (st.fire)
            {
                us.has_fired = true;
                us.last_fire = cycle;
                us.firings++;
                us.lane = 0;
            }
            else if (st.read)
            {
                us.lane++;
            }
        }

        // The halos: a load is a fill or the unit's firing; it pops the source while the
        // source has beats left (NB (D211): load i < N), else loads zeros
        for (size_t h = 0; h < this->halos.size(); h++)
        {
            HaloStep &hs = s.halos[h];
            hs.load = hs.fill || s.units[this->halos[h].to].fire;
            hs.pop = hs.load && this->left(h);
            hs.zero = hs.load && !hs.pop;
            this->hl[h] += hs.load;
        }

        // The buffers: a load is the producer's push, a take the consumer's firing (a halo's
        // pop when the link feeds a halo)
        for (size_t i = 0; i < this->links.size(); i++)
        {
            const Link &e = this->links[i];
            LinkStep &ls = s.links[i];
            LinkState &state = this->l[i];
            if (e.depth == 0)
            {
                continue;
            }
            // NB (D197): a held link is taken on its bank's row's first firing only
            ls.load = s.units[e.from].push;
            ls.take = e.hold ? s.units[e.to].take : this->halo_edge[i] >= 0 ?
                s.halos[this->halo_edge[i]].pop : s.units[e.to].fire;
            advance(state, ls, e.depth);
        }
        // A fork link's: a load the fork's beat taken (its units fire), a take its consumer's
        // firing
        for (size_t i = 0; i < this->fork_links.size(); i++)
        {
            const ForkLink &e = this->fork_links[i];
            LinkStep &ls = s.fork_links[i];
            ls.load = s.units[this->forks[e.fork][0]].fire;
            ls.take = s.units[e.to].fire;
            advance(this->fl[i], ls, e.depth);
        }

        bool frozen = drain_held;   // NB (D237): a drain's part held for the writer
        for (int k : this->outputs)
        {
            frozen = frozen || s.units[k].frozen;
        }
        s.cls = frozen ? STALL_OUT : busy ? BUSY : waits ? STALL_IN : FLUSH;
        this->classes[s.cls]++;
        if (this->finished())
        {
            s.end = true;
            this->span.end(cycle);
            this->runs++;
        }
        return s;
    }

    // The head unit's firings in this run, and its count n
    uint32_t firings() const { return this->order.empty() ? 0 : this->u[this->order[0]].firings; }
    uint32_t count() const { return this->order.empty() ? 0 : this->firings_per_run[this->order[0]]; }

    // The summary line of the run that ended, run index from 0
    // (docs/EVENTS.md): its classes add up to its busy cycles
    std::string run_line() const
    {
        char line[160];
        snprintf(line, sizeof(line),
            "run index=%d firings=%u busy=%ld stall_in=%ld stall_out=%ld flush=%ld",
            this->runs - 1, this->firings(), (long)this->classes[BUSY],
            (long)this->classes[STALL_IN], (long)this->classes[STALL_OUT],
            (long)this->classes[FLUSH]);
        return line;
    }

    // The current or last run: its start s and last cycle E, its jobs (per output), each
    // unit's T and n, and its cycles per class; runs ended so far
    SnaxRunSpan span;
    std::vector<uint32_t> jobs;
    std::vector<uint32_t> job_beats;        // per unit, its T: a result every T-th firing
    std::vector<uint32_t> rows;             // per unit, its ROWS: the bank's rows used
    std::vector<uint32_t> hold;             // per unit, its HOLD_BEATS: H without a bank
    std::vector<uint32_t> seed_jobs;        // per unit, its held seed's SEED_JOBS: jobs a load
    std::vector<uint32_t> drain;            // per unit, its drained output's parts this run
    std::vector<uint32_t> firings_per_run;  // per unit, its n
    int64_t classes[NB_CLASSES];
    int runs;

private:
    struct UnitState
    {
        std::vector<bool> slots;    // the pipeline, slot latency - 1 the head
        bool has_fired = false;
        int64_t last_fire = 0;
        uint32_t firings = 0;
        int lane = 0;
        uint32_t seed_loads = 0;    // a held seed's loads made this run
        uint32_t seed_swaps = 0;    // ahead: the loads swapped in (their first jobs fired)
        uint32_t seed_total = 0;    // the loads this run
        int seed_part = 0;          // the parts of its next load popped so far
        uint32_t drain_left = 0;    // a drained output's parts still in its register
    };

    struct LinkState
    {
        int occupancy = 0;
        int wptr = 0;
        int rptr = 0;
    };

    // A buffer's cycle, its load and take in ls: the slots before them, then the ring's
    // pointers and the occupancy after
    static void advance(LinkState &state, LinkStep &ls, int depth)
    {
        ls.wslot = state.wptr;
        ls.rslot = state.rptr;
        if (ls.load)
        {
            state.wptr = (state.wptr + 1) % depth;
        }
        if (ls.take)
        {
            state.rptr = (state.rptr + 1) % depth;
        }
        state.occupancy += (int)ls.load - (int)ls.take;
        ls.occupancy = state.occupancy;
    }

    // One cycle's choices into stepped.units, changing no state, the units blocked not
    // firing: forward, what each unit offers whatever its room; backward, in reverse order,
    // room, frozen, fire, read, push (an out-edge takes on its consumer's firing); *busy and
    // *waits for the cycle's class
    void decide(int64_t cycle, const std::vector<bool> &inputs, const std::vector<bool> &seeds,
        const std::vector<bool> &holds, const std::vector<bool> &outer_room, bool *busy,
        bool *waits, bool *drain_held)
    {
        size_t n = this->cfg.size();
        Step &s = this->stepped;
        std::fill(s.units.begin(), s.units.end(), UnitStep());
        std::fill(s.links.begin(), s.links.end(), LinkStep());
        std::fill(s.fork_links.begin(), s.fork_links.end(), LinkStep());
        std::fill(s.halos.begin(), s.halos.end(), HaloStep());
        s.cls = FLUSH;
        s.end = false;
        std::vector<bool> &avail = this->avail, &wants = this->wants,
            &would_fire = this->would_fire, &gives = this->gives, &head = this->head,
            &offer = this->offer;
        std::fill(this->fills.begin(), this->fills.end(), false);
        bool fill_busy = false, fill_waits = false;

        for (size_t k : this->order)
        {
            const UnitCfg &c = this->cfg[k];
            const UnitState &us = this->u[k];
            // a seeded unit's job's first beats (a bank's row's each) wait for its seed too;
            // NB (D190): a held input's beat is needed only on a row's first firing
            // NB (D197): a held link's too; NB (D227): without a bank, every H-th firing
            uint32_t d = us.firings % this->job_beats[k];
            bool first = d < this->rows[k];
            bool taking = us.firings % this->period(k) == 0;
            // NB (D211): a halo's source is needed only while it has beats left
            int h = this->halo_of[k];
            bool filling = h >= 0 && this->hl[h] < (uint32_t)this->halos[h].held;
            bool left = h >= 0 && this->left(h);
            bool linked = true, edge_beat = false;
            for (int i : this->ins[k])
            {
                const Link &e = this->links[i];
                bool beat = e.depth == 0 ? offer[e.from]
                    : this->l[i].occupancy > 0 || (e.hold && !taking);
                edge_beat = beat;
                linked = linked && (beat || (this->halo_edge[i] >= 0 && !left));
            }
            for (int i : this->fork_ins[k])
            {
                linked = linked && this->fl[i].occupancy > 0;
            }
            bool outer_src = h >= 0 && this->halos[h].input >= 0;
            // NB (D226): a held seed's job fires from its register once its load is in
            this->loading[k] = c.seed_parts > 0 && first && us.seed_loads <=
                us.firings / this->job_beats[k] / std::max<uint32_t>(this->seed_jobs[k], 1);
            bool seed_ok = c.seed_parts > 0 ? !this->loading[k] : (bool)seeds[k];
            this->outer_ok[k] = inputs[k] && (!c.seeded || !first || seed_ok) &&
                (!c.held || !taking || holds[k]) &&
                (!outer_src || !left || (*this->halo_in)[h]);
            avail[k] = this->outer_ok[k] && linked;
            bool ii_ok = !us.has_fired || cycle >= us.last_fire + c.ii;
            wants[k] = us.firings < this->firings_per_run[k] && ii_ok && !this->blocked[k] &&
                !filling;
            if (filling)    // a fill load: the source's beat (none in the flush), no room
            {
                bool there = outer_src ? (bool)(*this->halo_in)[h] : edge_beat;
                this->fills[h] = there || !left;
                fill_busy = fill_busy || this->fills[h];
                fill_waits = fill_waits || (outer_src && !this->fills[h]);
            }
            would_fire[k] = wants[k] && avail[k] && (c.span == 1 || us.lane == c.span - 1);
            // NB (D191): a bank gives on its job's last ROWS firings
            gives[k] = would_fire[k] && d >= this->job_beats[k] - this->rows[k];
            head[k] = c.latency > 0 && us.slots[c.latency - 1];
            offer[k] = c.latency > 0 ? head[k] : gives[k];
        }

        *busy = fill_busy;
        *waits = fill_waits;
        *drain_held = false;
        for (size_t h = 0; h < this->halos.size(); h++)
        {
            s.halos[h].fill = this->fills[h];
        }
        for (size_t r = n; r-- > 0;)
        {
            size_t k = this->order[r];
            const UnitCfg &c = this->cfg[k];
            const UnitState &us = this->u[k];
            UnitStep &st = s.units[k];
            bool room = outer_room[k];
            // NB (D237): a drained output sends a part while the writer has room; the unit
            // pushes into the register when it is empty or its last part leaves now
            if (c.drain)
            {
                st.drain = us.drain_left > 0 && outer_room[k];
                st.dpart = st.drain ? (int)(this->drain[k] - us.drain_left) : 0;
                room = us.drain_left == 0 || (us.drain_left == 1 && st.drain);
                *busy = *busy || st.drain;
                *drain_held = *drain_held || (us.drain_left > 0 && !outer_room[k]);
            }
            for (int i : this->outs[k])
            {
                const Link &e = this->links[i];
                // a halo's link is taken by its pop: a fill or a firing, the source not spent
                int h = this->halo_edge[i];
                bool take = e.hold ? s.units[e.to].take : h >= 0 ?
                    (this->fills[h] || s.units[e.to].fire) && this->left(h) : s.units[e.to].fire;
                room = room && (e.depth == 0 ? take : this->l[i].occupancy < e.depth || take);
            }
            st.frozen = c.latency > 0 ? head[k] && !room : gives[k] && !room;
            st.first = us.firings % this->job_beats[k] < this->rows[k];
            st.row = us.firings % this->rows[k];
            st.job = us.firings / this->job_beats[k];
            if (!st.frozen)
            {
                st.fire = would_fire[k];
                st.gives = gives[k];
                st.push = c.latency > 0 ? head[k] : gives[k];
                st.read = wants[k] && avail[k];
                st.lane = us.lane;
                bool in_gap = us.has_fired && cycle < us.last_fire + c.ii;
                *busy = *busy || st.fire || st.read || in_gap;
                *waits = *waits || (wants[k] && !this->outer_ok[k]);
            }
            st.seed = st.fire && st.first && c.seeded;
            st.take = st.fire && us.firings % this->period(k) == 0 &&
                (c.held || this->holding[k]);
            // NB (D236): ahead, a load's first job's first firing swaps it in
            uint32_t f = std::max<uint32_t>(this->seed_jobs[k], 1);
            st.swap = c.seed_ahead && st.fire && st.first && st.job % f == 0;
            // NB (D226): a held seed's load pops a part a cycle, before the job it seeds;
            // NB (D236): ahead, whenever the next register is free and loads are left
            bool free = us.seed_loads == us.seed_swaps + (st.swap ? 1u : 0u);
            if (c.seed_ahead ? seeds[k] && us.seed_loads < us.seed_total && free
                : this->loading[k] && us.firings < this->firings_per_run[k] && seeds[k])
            {
                st.pop = true;
                st.part = us.seed_part;
                *busy = true;
            }
        }
    }

    // Unit k's firings a held beat is kept: its bank's ROWS, else its HOLD_BEATS, else 1
    uint32_t period(size_t k) const
    {
        return this->cfg[k].rows > 1 ? this->rows[k] : this->cfg[k].hold_beats ? this->hold[k] : 1;
    }

    // Whether halo h's source has beats left: its loads below its unit's N
    bool left(size_t h) const
    {
        return this->hl[h] < this->firings_per_run[this->halos[h].to];
    }

    // Every unit has fired its n, nothing in flight, every buffer empty, every halo's N + H
    // loads made
    bool finished() const
    {
        for (size_t h = 0; h < this->halos.size(); h++)
        {
            if (this->hl[h] != this->firings_per_run[this->halos[h].to] + this->halos[h].held)
            {
                return false;
            }
        }
        for (size_t k = 0; k < this->u.size(); k++)
        {
            if (this->u[k].firings != this->firings_per_run[k] || this->u[k].drain_left)
            {
                return false;
            }
            for (bool slot : this->u[k].slots)
            {
                if (slot)
                {
                    return false;
                }
            }
        }
        for (const std::vector<LinkState> *v : {&this->l, &this->fl})
        {
            for (const LinkState &ls : *v)
            {
                if (ls.occupancy)
                {
                    return false;
                }
            }
        }
        return true;
    }

    std::vector<UnitCfg> cfg;
    std::vector<Link> links;
    std::vector<std::vector<int>> ins, outs;    // per unit, its in- and out-edges (link indices)
    std::vector<size_t> order;                  // the units in topological order
    std::vector<int> outputs;                   // the units owning the outer outputs
    std::vector<int> chain;                     // per unit, its chain's output (an index there)
    std::vector<std::vector<int>> forks;        // per fork, its units
    std::vector<ForkLink> fork_links;
    std::vector<std::vector<int>> fork_ins;     // per unit, the fork links into it
    std::vector<bool> holding;                  // per unit, a held link into it
    std::vector<Halo> halos;
    std::vector<int> halo_of;                   // per unit, its halo (-1: none)
    std::vector<int> halo_edge;                 // per link, the halo it feeds (-1: none)
    std::vector<uint32_t> hl;                   // per halo, its loads this run
    std::vector<bool> fills;                    // decide()'s: per halo, a fill load
    const std::vector<bool> *halo_in = nullptr; // step()'s: per halo, its outer source's valid
    std::vector<UnitState> u;
    std::vector<LinkState> l;
    std::vector<LinkState> fl;                  // per fork link
    // step()'s, sized at configure: its result and its passes' per-unit values
    Step stepped;
    std::vector<bool> avail, wants, would_fire, gives, head, offer, outer_ok, blocked;
    std::vector<bool> loading;      // per unit: a held seed's load due before its next firing
    std::vector<bool> no_seeds;     // the three-argument step's seeds, all there
    std::vector<bool> no_holds;     // the four-argument step's held inputs, all there
    std::vector<bool> no_halos;     // the five-argument step's halo sources, all there
};


// The RTL's <unit>_<port>_bcast, wires: lane 0 of beat, given to each of lanes
// lanes of type t in out (snax_words(lanes, t) words), within the cycle (module doc)
inline void snax_broadcast(const uint64_t *beat, int lanes, SnaxType t, uint64_t *out)
{
    const uint64_t x = snax_lane_get(beat, t.width, 0);
    std::fill(out, out + snax_words(lanes, t), 0);     // snax_lane_set ORs into a word
    for (int l = 0; l < lanes; l++)
    {
        snax_lane_set(out, t.width, l, x);
    }
}


// The elements of a beat map: with a copied unit's levels' counts and the port's
// strides (outermost first) and its lane stride, lane l of the copy (c_0, ..., c_n) is element
// l * lane + sum c_i * strides[i] of the port's beat, for each copy (the last level fastest)
// and lane in turn
inline std::vector<int> snax_beat_positions(const std::vector<int> &copies,
    const std::vector<int> &strides, int lane, int lanes)
{
    std::vector<int> pos = {0};
    for (size_t i = 0; i < copies.size(); i++)
    {
        std::vector<int> next;
        for (int p : pos)
        {
            for (int c = 0; c < copies[i]; c++)
            {
                next.push_back(p + c * strides[i]);
            }
        }
        pos.swap(next);
    }
    std::vector<int> out;
    for (int p : pos)
    {
        for (int l = 0; l < lanes; l++)
        {
            out.push_back(p + l * lane);
        }
    }
    return out;
}

// The 64-bit words of n elements of t: whole words, or one holding a slice
inline int snax_beat_words(int n, SnaxType t)
{
    return std::max(1, (n * t.width + 63) / 64);
}

// A port of a copied unit: its element type, one copy's lanes at the datapath, and per copy
// and lane (copy-major) the element of the beat it takes or gives
struct SnaxCopyPort
{
    SnaxType type = {64, true};
    int lanes = 1;
    std::vector<int> pos;

    int elements() const
    {
        return this->pos.empty() ? 0 : *std::max_element(this->pos.begin(), this->pos.end()) + 1;
    }
};

// SnaxCopies: a copied unit, one datapath per copy, each evaluated and clocked with the
// same enables, so the copies fire in lockstep under the group's one rule. Its ports carry the
// beat as the group sees it: input j's copy c lane l is element ins[j].pos[c * lanes + l] of
// the input's beat (its beat map's, so a shared level's copies take the same elements and a
// broadcast's lanes one), and the output's copy c lane l goes to element out.pos[c * lanes + l].
// A linked port's map is copy-major (copy c's lanes from element c * lanes), so a link, a
// LinkBuffer per copy (a SnaxCopies of them), joins copy c of one unit to copy c of the next.
class SnaxCopies : public SnaxDatapath
{
public:
    SnaxCopies(std::vector<std::unique_ptr<SnaxDatapath>> copies, std::vector<SnaxCopyPort> ins,
        SnaxCopyPort out) : copies(std::move(copies)), ins(std::move(ins)), out_port(std::move(out))
    {
        for (const SnaxCopyPort &p : this->ins)
        {
            this->in_words.push_back(snax_beat_words(p.elements(), p.type));
        }
        this->out_words = snax_beat_words(this->out_port.elements(), this->out_port.type);
        this->out_.assign(this->out_words, 0);
        this->latency = this->copies[0]->latency;
        this->span = this->copies[0]->span;
        this->scratch.resize(this->copies.size());
        this->ptrs.resize(this->copies.size());
        for (size_t c = 0; c < this->copies.size(); c++)
        {
            for (size_t j = 0; j < this->ins.size(); j++)
            {
                this->scratch[c].emplace_back(this->copies[c]->in_words[j], 0);
            }
            for (std::vector<uint64_t> &w : this->scratch[c])
            {
                this->ptrs[c].push_back(w.data());
            }
        }
    }

    // NB (D217): each copy's lanes cut from the beat by its map, the copies' outputs put back
    void eval(const std::vector<const uint64_t *> &in, const SnaxEnables &en) override
    {
        for (size_t c = 0; c < this->copies.size(); c++)
        {
            for (size_t j = 0; j < this->ins.size(); j++)
            {
                const SnaxCopyPort &p = this->ins[j];
                std::vector<uint64_t> &w = this->scratch[c][j];
                std::fill(w.begin(), w.end(), 0);
                for (int l = 0; l < p.lanes; l++)
                {
                    snax_lane_set(w.data(), p.type.width, l,
                        snax_lane_get(in[j], p.type.width, p.pos[c * p.lanes + l]));
                }
            }
            this->copies[c]->eval(this->ptrs[c], en);
        }
        const SnaxCopyPort &o = this->out_port;
        std::fill(this->out_.begin(), this->out_.end(), 0);
        for (size_t c = 0; c < this->copies.size(); c++)
        {
            for (int l = 0; l < o.lanes; l++)
            {
                snax_lane_set(this->out_.data(), o.type.width, o.pos[c * o.lanes + l],
                    snax_lane_get(this->copies[c]->out().data(), o.type.width, l));
            }
        }
    }

    void commit(const SnaxEnables &en) override
    {
        for (std::unique_ptr<SnaxDatapath> &d : this->copies)
        {
            d->commit(en);
        }
    }

    bool set_scalar(const std::string &slot, uint64_t bits) override
    {
        bool ok = true;
        for (std::unique_ptr<SnaxDatapath> &d : this->copies)
        {
            ok = d->set_scalar(slot, bits) && ok;
        }
        return ok;
    }

    size_t nb_copies() const { return this->copies.size(); }
    const SnaxDatapath &copy(size_t c) const { return *this->copies[c]; }

private:
    std::vector<std::unique_ptr<SnaxDatapath>> copies;
    std::vector<SnaxCopyPort> ins;
    SnaxCopyPort out_port;
    std::vector<std::vector<std::vector<uint64_t>>> scratch;    // per copy and input
    std::vector<std::vector<const uint64_t *>> ptrs;
};

// A copied port's map: by its beat map (strides outermost first, then the lane stride), or
// copy-major on a link (empty strides; copy c's lanes from element c * stored, all one
// element with a lane stride of 0, a held link's one-lane beat)
inline SnaxCopyPort snax_copy_port(const std::vector<int> &copies, SnaxType type, int lanes,
    const std::vector<int> &beat, int stored = -1, bool one = false)
{
    SnaxCopyPort p;
    p.type = type;
    p.lanes = lanes;
    if (!beat.empty())
    {
        p.pos = snax_beat_positions(copies, std::vector<int>(beat.begin(), beat.end() - 1),
            beat.back(), lanes);
        return p;
    }
    int n = 1;
    for (int c : copies)
    {
        n *= c;
    }
    stored = stored < 0 ? lanes : stored;
    for (int c = 0; c < n; c++)
    {
        for (int l = 0; l < lanes; l++)
        {
            p.pos.push_back(c * stored + (one ? 0 : l));
        }
    }
    return p;
}


// The retyper of a port of several types (module doc): its types, widest first, and per type
// each (copy, lane)'s element, copy-major; words, the widest beat's
struct SnaxRetyper
{
    std::vector<SnaxType> types;
    std::vector<std::vector<int>> pos;
    int words = 0;

    // types widest first and per type its beat map ([strides..., lane] on a copied unit, with
    // copies its levels; none without, lane l element l), lanes a copy's, words the port's: ""
    // or why they cannot be one port's (widths not strictly decreasing, mixed signedness, a
    // type's beat not whole words or past the widest's)
    std::string configure(const std::vector<SnaxType> &types,
        const std::vector<std::vector<int>> &maps, const std::vector<int> &copies, int lanes,
        int words)
    {
        this->types = types;
        this->words = words;
        this->pos.clear();
        if (types.size() < 2 || (!copies.empty() && maps.size() != types.size()))
        {
            return "two types or more, with copies a beat map per type";
        }
        for (size_t t = 0; t < types.size(); t++)
        {
            if (t > 0 && (types[t].width >= types[t - 1].width ||
                types[t].is_signed != types[0].is_signed))
            {
                return "widths strictly decreasing, all signed or all unsigned";
            }
            if (copies.empty())
            {
                this->pos.push_back(snax_beat_positions({}, {}, 1, lanes));
            }
            else if (maps[t].size() != copies.size() + 1)
            {
                return "a beat map per type: a stride per copy level and the lane's";
            }
            else
            {
                this->pos.push_back(snax_beat_positions(copies, std::vector<int>(maps[t].begin(),
                    maps[t].end() - 1), maps[t].back(), lanes));
            }
            int bits = (*std::max_element(this->pos[t].begin(), this->pos[t].end()) + 1) *
                types[t].width;
            if (bits % 64 || bits > 64 * words || (t == 0 && bits != 64 * words))
            {
                return "type " + std::to_string(t) + "'s beat is " + std::to_string(bits) +
                    " bits; each type's is whole words, the widest's the port's " +
                    std::to_string(words);
            }
        }
        return "";
    }

    // The words of type t's beat: the first of the port's
    int words_of(size_t t) const
    {
        return (*std::max_element(this->pos[t].begin(), this->pos[t].end()) + 1) *
            this->types[t].width / 64;
    }

    // NB (D231): an input's retyper, the streamer's beat of type t to the unit's widest one
    void widen(const uint64_t *in, size_t t, uint64_t *out) const
    {
        if (t == 0)
        {
            std::copy(in, in + this->words, out);
            return;
        }
        std::fill(out, out + this->words, 0);   // snax_lane_set ORs into a word
        const SnaxType &w = this->types[0], &n = this->types[t];
        for (size_t i = 0; i < this->pos[0].size(); i++)
        {
            // a shared element (stride 0) is set by each of its (copy, lane)s, one value
            snax_lane_set(out, w.width, this->pos[0][i],
                snax_lane_cast(snax_lane_get(in, n.width, this->pos[t][i]), n, w));
        }
    }

    // NB (D231): an output's retyper, the unit's widest beat to the writer's of type t
    void narrow(const uint64_t *in, size_t t, uint64_t *out) const
    {
        if (t == 0)
        {
            std::copy(in, in + this->words, out);
            return;
        }
        std::fill(out, out + this->words, 0);
        const SnaxType &w = this->types[0], &n = this->types[t];
        for (size_t i = 0; i < this->pos[0].size(); i++)
        {
            snax_lane_set(out, n.width, this->pos[t][i],
                snax_lane_get(in, w.width, this->pos[0][i]));
        }
    }
};


// SnaxGroupDatapaths: a group's datapaths (snax_datapath.hpp) wired as the
// component wires them, one per unit, one LinkBuffer per link of depth >= 1
// and one per fork link, so the component (snax_group.cpp) and the tests run
// the same cycle:
//
//   en = the rule's step
//   for each fork link: eval(the fork's outer beat, en)
//   for each unit, producer before consumer: eval(its inputs' sources, en)
//   for each unit and buffer: commit(en)
//
// An input's source is an outer port (the streamer's beat, moved when the
// unit fires), a wire (the producer's output from its eval this cycle) or a
// buffer (its slot rslot, written in an earlier cycle; a fork link's loaded
// with the fork's beat when its units fire). A unit takes each in-edge and
// fork link on its to_input; its other inputs are outer, in port order (a
// forked input's beat given to each of its units). A held link's consumer
// takes its buffer's beat into the link's hold register on the rule's take
// and, every firing of the row, the register's lane 0 on each of its lanes
// (snax_broadcast): the RTL's <unit>_<port>_hold and its _bcast. wire() takes
// the edges and the order from the configured rule. A halo's HaloLink takes
// its source's beat (the outer beat its first tap stands for, or its link's:
// a wire's producer output, a buffer's slot), zeros on the rule's zero, loads
// on its load, and gives its unit's taps, tap t on the unit's input taps[t].
class SnaxGroupDatapaths
{
public:
    // A held link's broadcast: its consumer's lanes and element type
    struct Held
    {
        int lanes = 0;
        SnaxType type = {64, true};
        bool copied = false;    // into a copied unit: the register as it is, each copy's
                                // lane given to its lanes by the unit's map (SnaxCopies)
    };

    std::vector<std::unique_ptr<SnaxDatapath>> units;
    std::vector<std::unique_ptr<SnaxDatapath>> buffers;         // per link; null for a wire
    std::vector<std::unique_ptr<SnaxDatapath>> fork_buffers;    // per fork link
    std::vector<std::unique_ptr<SnaxDatapath>> halo_links;      // per halo, a HaloLink
    std::vector<Held> held;     // per held link, set before wire(); absent ones: none held

    // The rule's links, its topological order and the unit owning the first outer output;
    // per unit and input, the link feeding it (-1: an outer input; -2 - i: fork link i)
    void wire(const SnaxGroupRule &rule)
    {
        this->links = rule.edges();
        this->fork_links = rule.fork_edges();
        this->fork_heads.clear();
        for (const SnaxGroupRule::ForkLink &e : this->fork_links)
        {
            this->fork_heads.push_back(rule.fork_units()[e.fork][0]);
        }
        this->order = rule.topological();
        this->output = rule.output_unit();
        this->feeds.assign(this->units.size(), {});
        this->in.assign(this->units.size(), {});
        for (size_t k = 0; k < this->units.size(); k++)
        {
            this->feeds[k].assign(this->units[k]->in_words.size(), -1);
            this->in[k].assign(this->units[k]->in_words.size(), nullptr);
        }
        for (size_t i = 0; i < this->links.size(); i++)
        {
            this->feeds[this->links[i].to][this->links[i].to_input] = i;
        }
        for (size_t i = 0; i < this->fork_links.size(); i++)
        {
            this->feeds[this->fork_links[i].to][this->fork_links[i].to_input] = -2 - (int)i;
        }
        this->held.resize(this->links.size());
        this->hold_regs.assign(this->links.size(), {});
        this->wide.assign(this->links.size(), {});
        for (size_t i = 0; i < this->links.size(); i++)
        {
            if (this->links[i].hold)
            {
                this->hold_regs[i].assign(this->units[this->links[i].from]->out_words, 0);
                this->wide[i].assign(snax_words(this->held[i].lanes, this->held[i].type), 0);
            }
        }
        // A halo's taps: per unit and input its (halo, tap), or (-1, 0)
        this->halos = rule.halo_links();
        this->tap_of.assign(this->units.size(), {});
        for (size_t k = 0; k < this->units.size(); k++)
        {
            this->tap_of[k].assign(this->units[k]->in_words.size(), {-1, 0});
        }
        for (size_t h = 0; h < this->halos.size(); h++)
        {
            const SnaxGroupRule::Halo &x = this->halos[h];
            for (size_t t = 0; t < x.taps.size(); t++)
            {
                this->tap_of[x.to][x.taps[t]] = {(int)h, (int)t};
            }
            this->zeros.resize(std::max(this->zeros.size(),
                (size_t)this->halo_links[h]->in_words[0]), 0);
        }
        this->hen.assign(this->halo_links.size(), SnaxEnables());
        this->halo_in.assign(1, nullptr);
        this->en.assign(this->units.size(), SnaxEnables());
        this->ben.assign(this->buffers.size(), SnaxEnables());
        this->fen.assign(this->fork_buffers.size(), SnaxEnables());
        this->buffer_in.assign(1, nullptr);
    }

    // One cycle with the rule's step; outer[k], unit k's outer inputs' beats in port order
    // (any words when it does not fire). The first outer output's unit's output, valid when
    // it pushes; any unit's is out(k).
    const std::vector<uint64_t> &cycle(const SnaxGroupRule::Step &step,
        const std::vector<std::vector<const uint64_t *>> &outer)
    {
        std::vector<SnaxEnables> &en = this->en, &ben = this->ben;
        for (size_t k = 0; k < this->units.size(); k++)
        {
            const SnaxGroupRule::UnitStep &u = step.units[k];
            en[k].fire = u.fire;
            en[k].first = u.first;
            en[k].read = u.read;
            en[k].lane = u.lane;
            en[k].row = u.row;
            en[k].en = u.fire;
            en[k].adv = !u.frozen;  // NB (D229): a pipelined unit's registers move with its slots
        }
        for (size_t i = 0; i < this->buffers.size(); i++)
        {
            ben[i].load = step.links[i].load;
            ben[i].wslot = step.links[i].wslot;
            ben[i].rslot = step.links[i].rslot;
        }
        for (size_t i = 0; i < this->fork_buffers.size(); i++)
        {
            fen[i].load = step.fork_links[i].load;
            fen[i].wslot = step.fork_links[i].wslot;
            fen[i].rslot = step.fork_links[i].rslot;
            this->buffer_in[0] = outer[this->fork_heads[i]][this->fork_links[i].from_input];
            this->fork_buffers[i]->eval(this->buffer_in, fen[i]);
        }
        for (size_t k : this->order)
        {
            std::vector<const uint64_t *> &in = this->in[k];
            // NB (D211): a halo's source (its first tap's outer beat or link), zeros in its
            // flush, through its HaloLink before the unit reads its taps
            for (size_t h = 0; h < this->halos.size(); h++)
            {
                if (this->halos[h].to != (int)k)
                {
                    continue;
                }
                int j0 = this->halos[h].taps[0], i = this->feeds[k][j0];
                size_t o = 0;
                for (int j = 0; j < j0; j++)
                {
                    o += this->feeds[k][j] == -1 && this->tap_of[k][j].first < 0;
                }
                const uint64_t *src = i >= 0 ? (this->buffers[i] ? this->buffers[i]->out().data()
                    : this->units[this->links[i].from]->out().data()) : outer[k][o];
                this->halo_in[0] = step.halos[h].zero ? this->zeros.data() : src;
                this->hen[h].load = step.halos[h].load;
                this->halo_links[h]->eval(this->halo_in, this->hen[h]);
            }
            size_t o = 0;
            for (size_t j = 0; j < in.size(); j++)
            {
                int i = this->feeds[k][j];
                int h = this->tap_of[k][j].first, t = this->tap_of[k][j].second;
                if (h >= 0)
                {
                    const SnaxDatapath &x = *this->halo_links[h];
                    o += t == 0 && i == -1;     // an outer source's beat, the halo's input
                    in[j] = x.out().data() + t * (x.out_words / x.out_beats);
                    continue;
                }
                if (i >= 0 && this->links[i].hold)
                {
                    // NB (D197): popped into the hold register on the row's first firing
                    if (step.units[k].take)
                    {
                        const std::vector<uint64_t> &beat = this->buffers[i]->out();
                        std::copy(beat.begin(), beat.end(), this->hold_regs[i].begin());
                        if (!this->held[i].copied)
                        {
                            snax_broadcast(this->hold_regs[i].data(), this->held[i].lanes,
                                this->held[i].type, this->wide[i].data());
                        }
                    }
                    in[j] = this->held[i].copied ? this->hold_regs[i].data()
                        : this->wide[i].data();
                }
                else if (i >= 0)
                {
                    const SnaxDatapath *src = this->buffers[i] ? this->buffers[i].get()
                        : this->units[this->links[i].from].get();
                    in[j] = src->out().data();
                }
                else if (i < -1)
                {
                    in[j] = this->fork_buffers[-2 - i]->out().data();
                }
                else
                {
                    in[j] = outer[k][o++];
                }
            }
            this->units[k]->eval(in, en[k]);
            for (size_t i = 0; i < this->links.size(); i++)
            {
                if (this->links[i].from == (int)k && this->buffers[i])
                {
                    this->buffer_in[0] = this->units[k]->out().data();
                    this->buffers[i]->eval(this->buffer_in, ben[i]);
                }
            }
        }
        for (size_t k = 0; k < this->units.size(); k++)
        {
            this->units[k]->commit(en[k]);
        }
        for (size_t i = 0; i < this->buffers.size(); i++)
        {
            if (this->buffers[i])
            {
                this->buffers[i]->commit(ben[i]);
            }
        }
        for (size_t i = 0; i < this->fork_buffers.size(); i++)
        {
            this->fork_buffers[i]->commit(fen[i]);
        }
        for (size_t h = 0; h < this->halo_links.size(); h++)
        {
            this->halo_links[h]->commit(this->hen[h]);
        }
        return this->units[this->output]->out();
    }

    // Unit k's output after the last cycle()
    const std::vector<uint64_t> &out(size_t k) const { return this->units[k]->out(); }

private:
    std::vector<SnaxGroupRule::Link> links;
    std::vector<SnaxGroupRule::ForkLink> fork_links;
    std::vector<int> fork_heads;    // per fork link, its fork's first unit
    std::vector<SnaxGroupRule::Halo> halos;
    std::vector<std::vector<std::pair<int, int>>> tap_of;  // per unit and input: (halo, tap)
    std::vector<SnaxEnables> hen;   // per halo
    std::vector<const uint64_t *> halo_in;
    std::vector<uint64_t> zeros;    // a flush load's input
    std::vector<size_t> order;
    size_t output = 0;
    std::vector<std::vector<int>> feeds;
    // cycle()'s, sized at wire(): the enables, each unit's input words, a buffer's input
    std::vector<SnaxEnables> en, ben, fen;
    std::vector<std::vector<uint64_t>> hold_regs, wide;     // per link: a held one's register
                                                            // and its lanes
    std::vector<std::vector<const uint64_t *>> in;
    std::vector<const uint64_t *> buffer_in;
};



// The Chisel's FifoPacker, cycle for cycle (module doc)
struct SnaxPacker
{
    int d_out = 1;
    int slice = 0;
    uint64_t word = 0;

    void clear()
    {
        this->slice = 0;
        this->word = 0;
    }

    bool sending(bool last) const
    {
        return this->slice == this->d_out - 1 || last;
    }

    bool room(bool ready, bool last) const
    {
        return ready || !this->sending(last);
    }

    // A push of value: true, with the word in *out, when it sends
    bool push(uint64_t value, bool last, uint64_t *out)
    {
        const int bits = 64 / this->d_out;
        const uint64_t mask = bits == 64 ? ~(uint64_t)0 : (((uint64_t)1 << bits) - 1);
        if (this->slice == 0)
        {
            this->word = 0;
        }
        this->word |= (value & mask) << (this->slice * bits);
        if (this->sending(last))
        {
            *out = this->word;
            this->slice = 0;
            return true;
        }
        this->slice++;
        return false;
    }
};


// The Chisel's FifoSlicer, cycle for cycle (module doc)
struct SnaxSlicer
{
    int d_in = 1;
    bool full = false;
    int count = 0;
    uint64_t word = 0;

    void clear()
    {
        this->full = false;
        this->count = 0;
        this->word = 0;
    }

    // Whether it takes the reader's word this cycle, on its state before the cycle's pop:
    // empty, or pop is its last
    bool open(bool pop) const
    {
        return !this->full || (pop && this->count == this->d_in - 1);
    }

    // A pop: the slice at count, in the low bits; the last empties it
    uint64_t pop()
    {
        const int bits = 64 / this->d_in;
        const uint64_t mask = bits == 64 ? ~(uint64_t)0 : (((uint64_t)1 << bits) - 1);
        uint64_t slice = (this->word >> (this->count * bits)) & mask;
        if (this->count == this->d_in - 1)
        {
            this->full = false;
            this->count = 0;
        }
        else
        {
            this->count++;
        }
        return slice;
    }

    // A word taken from the reader, its first slice next
    void take(uint64_t word)
    {
        this->word = word;
        this->full = true;
        this->count = 0;
    }
};
