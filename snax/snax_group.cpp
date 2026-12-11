/*
 * Copyright 2026 KU Leuven.
 * Licensed under the Apache License, Version 2.0, see LICENSE for details.
 * SPDX-License-Identifier: Apache-2.0
 */

// SnaxGroup: one group of accelerator.json, its
// units' datapaths under one control model, generic, every number a property
// read at run time (get_js_config), so a design point compiles nothing. The
// control model is snax_group.hpp's SnaxGroupRule (the `<tag>_<group>_ctrl` of
// snax-forge's Chisel), the datapaths snax_datapath.hpp's classes, wired by
// SnaxGroupDatapaths; this file is the component around them.
//
// Properties (a missing one, a wrong type or a bad value is a fatal error
// naming it):
//   units      the group's units. Each an object:
//                name, datapath     the instance, a catalogue datapath
//                                   (snax_datapath.hpp's registry)
//                inputs             per BRM input, in port order: the outer
//                                   port's name, or "" for an input a link
//                                   feeds (exactly one; a unit of span > 1
//                                   has no outer one but its seed); a name
//                                   several units give is a forked input,
//                                   one reader's for the heads of
//                                   their chains, alike on each (never a seed)
//                seed               the index in inputs of a fold's seed (the
//                                   last, an outer port, taken once per job:
//                                   one element in one word, a Mac's its
//                                   output's lanes), or -1
//                output             the outer output's port name, or ""
//                                   (linked); each chain's sink has one
//                in_widths, in_signed, out_width, out_signed, op_width,
//                op_signed          each input's, the output's and the op's
//                                   element type (snax_types.hpp: 8 to 64
//                                   bits, signed or not)
//                lanes              elements per input beat
//                d_in               optional, per input: an outer input's pops
//                                   per 64-bit word, through a slicer when
//                                   above 1 (2, 4 or 8, lanes x width x d_in
//                                   = 64 bits); absent, 1 for each
//                broadcast          optional, per input: an outer input read
//                                   as one lane a beat and given to all lanes
//                                   (snax_group.hpp's snax_broadcast), so
//                                   its words and d_in count one lane; never
//                                   the seed, linked only when held; absent,
//                                   false
//                hold               optional, per input: a broadcast input
//                                   of a bank, read once a row and kept:
//                                   its beat moved only on a row's first firing
//                                   (the rule's take), the unit using the beat
//                                   it holds on the others; outer, or a held
//                                   link's (its one-lane beat popped into the
//                                   hold register); never the seed or forked;
//                                   or, with hold_beats, an outer broadcast
//                                   input of a unit without a bank, taken
//                                   every HOLD_BEATS-th firing; absent, false
//                hold_beats         optional: a unit without a bank whose held
//                                   inputs are kept for HOLD_BEATS firings,
//                                   from the start; absent, false
//                copies             optional: a copied unit's levels' counts,
//                                   outermost first: one datapath per
//                                   copy, all on the rule's enables
//                                   (snax_group.hpp's SnaxCopies)
//                beats, out_beat    with copies: per input, and its output,
//                                   its beat map, [strides..., lane] (lane l
//                                   of copy (c_i) is element l * lane +
//                                   sum c_i * strides[i] of the beat), or []
//                                   on a link (copy-major: a link joins copy
//                                   c to copy c, a buffer per copy); an outer
//                                   port's beat is its map's elements, sliced
//                                   or packed one channel a slice of
//                                   64 / (width x d) elements, one slicer or
//                                   packer a channel; no halo
//                typed              optional: its ports of several types
//                                   (accelerator.json's dtypes), in port
//                                   order, each an object: input, its index
//                                   in inputs (an outer input, not the seed,
//                                   broadcast, held, sliced, forked or a
//                                   halo's), -1 its outer output (not
//                                   packed); widths, each type's bits, widest
//                                   first, the first the port's; signed, all
//                                   alike, the port's; with copies beats, a
//                                   beat map per type as beats', the first
//                                   the port's. Each type's beat is whole
//                                   words, at most the port's; a retyper
//                                   (snax_group.hpp's SnaxRetyper) between
//                                   the port and the unit, its type the
//                                   start's
//                rows               optional: a Mac's bank rows R, its
//                                   ROWS from the start; absent, 1
//                carry              optional: its seed is carried, the
//                                   unit's own output: taken every job, its
//                                   value given as 0 while the job is below
//                                   CARRY, from the start; absent, false
//                seed_parts         optional: its seed is held, P parts
//                                   a load, each a beat of the seed's words
//                                   / P (its reader's channels) into part p's
//                                   words of a register of the seed's beat,
//                                   loaded before the first of every
//                                   SEED_JOBS jobs (from the start) and kept
//                                   (snax_group.hpp's rule); a copied unit's
//                                   its whole beat (its map's), routed from
//                                   the register; never carried, a bank's or
//                                   sliced; absent, 0
//                seed_ahead         optional, with seed_parts: the parts go
//                                   into a second register, popped while it
//                                   is free, which the swap of the load's
//                                   first job makes the seed; absent, false
//                drain_parts        optional, on a chain's sink of one
//                                   output (no packer, no bank, not carried):
//                                   its output drained in parts, one per
//                                   type (typed's widths, or its one type),
//                                   P_t; the writer moves the widest type's
//                                   words / P_0 a beat (its num_channel),
//                                   part p words [p B, (p + 1) B) of the
//                                   result's beat at the task's type, kept in
//                                   a register from its push; absent, none
//                op                 SimdLanes' op (add ... max, axpby,
//                                   axpbypcz, requant, threshold, iexp,
//                                   recip, qmul or rqadd); a fold's add or
//                                   max
//                k                  SimdLanes' constant at one stream,
//                                   decimal ("0", "-3"), its second operand
//                                   at opType for every lane; "" at two
//                k1, k2, k3         axpby's and axpbypcz's baked k1, k2
//                                   and k3, decimal; "" when not baked
//                d, lo, hi          axpbypcz's, requant's, qmul's and
//                                   rqadd's divisor d (a power of two), the
//                                   last three's bounds lo and hi,
//                                   threshold's hi, decimal; "" when the op
//                                   has none or reads it from its CSR
//                stages             optional: SimdLanes' pipeline registers,
//                                   its latency; absent, 0
//                scalars            the slots read from CSRs (k at one
//                                   stream, k1, k2, k3; d, lo and hi of
//                                   requant, qmul and rqadd), in CSR order, each
//                                   [slot, words]: 1 word, or 2 at 64 bits
//                                   (low first), sent at each start
//                accumulate, reg_out  Mac's variant
//                latency, ii, span  the unit's timing
//                t                  a result every t-th firing, fixed (1 for a
//                                   unit without a fold, params.T), or 0: a
//                                   fold's JOB_BEATS, from the start
//   links      the edges between the units, each an object: from and to, the
//              producer's and the consumer's names; to_input, the consumer's
//              input it feeds (an index in its inputs, one left ""); depth, 0 a
//              wire, >= 1 a buffer (a LinkBuffer of that many beats); hold,
//              optional, true into a held input (a buffer of one-lane beats,
//              taken once a bank row). The edges are chains, each a tree of
//              links ending at its sink (a join, one link an input), joined by
//              the forked inputs: SnaxGroupRule refuses a fork of links, two
//              links into one input, and chains no fork joins
//   fork_links optional: a fork's buffered branches, each an object: fork, the
//              forked input's port name (its reader's); to and to_input, the
//              consumer (after every unit of the fork) and its input left "";
//              depth >= 1, the LinkBuffer the fork's taken beats enter, one an
//              entry, popped by the consumer's firings (snax_group.hpp)
//   halos      optional: the halo links, each an object: to, the unit;
//              taps, its inputs in tap order (indices in its inputs), the
//              first the stream's (an outer port, maybe sliced, or one a link
//              feeds), the others left "" and fed by the halo alone; held, H,
//              the beats its HaloLink holds. The link takes the stream's beat
//              on the rule's load (the source moved or popped only on its pop,
//              zeros in the flush) and gives tap t to inputs[taps[t]]
//   csr_base   the group's first CSR, for the trace
//
// Ports:
//   <unit>_<port>  io masters to the streamer's reader_<i> and writer_<j>, one
//                  per outer port, each beat its port's words (the mover's
//                  num_channel must match), or one word for a sliced input
//                  (d_in above 1) or a packed output (d_out above 1): a probe
//                  (size 0) of every port, then the beats moved, so nothing
//                  moves unless the rule says so; a sliced input's reader is
//                  probed and moved only when its slicer takes a word; a
//                  forked input's beat is moved once, when all its units fire;
//                  a typed port moves all its words at every type, the words
//                  past a narrower type's own its streamer's channels off (0
//                  read, dropped written: ENABLED_CHANNEL)
//   ctrl           io slave: a start, a JOBS per output (each chain's, in the
//                  outputs' unit order) then the T of each unit with t 0, in
//                  unit order, 32-bit words (a group without one: the JOBS and a
//                  word 1, as SnaxShell sends it), then per unit in unit order
//                  its ROWS (a bank's: 1 to rows, dividing its T), its CARRY (a
//                  carried seed's), its SEED_JOBS (a held seed's, 1 or more),
//                  its scalars' words and its HOLD_BEATS (a
//                  hold_beats unit's: 1 or more), then each typed port's
//                  type in port order (its <PORT>_TYPE, an index in its
//                  widths), in CSR order, the scalars setting their slots and
//                  the types holding through the run; refused (DENIED, after a
//                  warning) while busy. A JOBS or any T 0 (the empty run, which
//                  the shell never sends) is answered and ignored; a firing
//                  count past 32 bits is a fatal error
//   busy           wire<bool> master, driven on every change, in the cycle the
//                  change is decided: true in the cycle a start is taken (busy
//                  from the next), false in the run's last cycle
//   mark           wire<uint32_t> slave, core 0's writes to CSR 0x7C5: a snapshot
//                  of the counters, running totals since boot (the run lines'
//                  classes and every unit's firings and pushes), as snap lines;
//                  the end of the simulation takes the last one, mark -1
//
// Its event runs every busy cycle, so it runs before the streamer's step.
//
// Events, fire, push and class lines and VCD signals: docs/EVENTS.md. Per-unit
// events of a linked group are not written yet.

#include <algorithm>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>
#include <vp/vp.hpp>
#include <vp/itf/io.hpp>
#include <vp/itf/wire.hpp>
#include "snax_events.hpp"
#include "snax_group.hpp"
#include "snax_props.hpp"


class SnaxGroup : public vp::Component
{
public:
    SnaxGroup(vp::ComponentConf &config);

private:
    static vp::IoReqStatus ctrl_req(vp::Block *__this, vp::IoReq *req);
    static void cycle_handler(vp::Block *__this, vp::ClockEvent *event);
    static void mark_sync(vp::Block *__this, uint32_t mark);
    void reset(bool active) override;
    void stop() override;
    // The counters as snap lines, mark the snapshot's (-1 at the end)
    void snap(int64_t mark);

    SnaxType type_prop(js::Config *config, const char *width, const char *is_signed,
        const std::string &where);
    bool probe(vp::IoMaster &port, bool is_write);
    void move(vp::IoMaster &port, bool is_write, uint64_t *beat, int words);

    vp::Trace trace;
    SnaxProps props;
    SnaxEvents ev;
    vp::IoSlave ctrl_itf;
    vp::WireMaster<bool> busy_itf;
    vp::WireSlave<uint32_t> mark_itf;
    vp::ClockEvent cycle_event;
    vp::IoReq beat_req;
    SnaxSignals sigs;
    SnaxSignal sig_busy;
    SnaxSignal sig_fire;
    SnaxSignal sig_push;
    SnaxSignal sig_class;

    // An outer input: its port, its units (two or more: a forked input), its words per
    // beat, the beat taken, and whether it is the unit's seed (taken once per job); with d_in
    // above 1 its slicer, the beat its slice, and the beat id of the word it holds (-1
    // untagged); a broadcast's type, the unit's lanes and the unit's beat, the beat's lane 0
    // in each lane; the beat id taken this cycle (-1 none)
    struct OuterIn
    {
        vp::IoMaster itf;
        std::string name;
        std::vector<size_t> units;
        int words;
        std::vector<uint64_t> beat;
        bool seed = false;
        // with d_in above 1 one slicer per channel, all popping and taking together (a
        // copied unit's beat of channels x 64 / d_in bits; one channel without copies)
        std::vector<SnaxSlicer> slicers = std::vector<SnaxSlicer>(1);
        std::vector<uint64_t> words_in;     // the reader's words a slicer take moves
        bool copied = false;    // its unit's: the beat as its map takes it, no broadcast wires
        long word_id = -1;
        bool broadcast = false;
        bool hold = false;      // held for a bank row: moved on the rule's take
        int parts = 0;          // a held seed's parts P: moved on the rule's pop, into reg
        std::vector<uint64_t> reg;  // a held seed's register: the seed's beat, P beats long
        bool ahead = false;     // its parts popped into next, which the rule's swap makes reg
        std::vector<uint64_t> next; // ahead: the next load's register
        int halo = -1;          // a halo's source: moved (or popped) on the halo's pop
        SnaxType type = {64, true};
        int lanes = 1;
        std::vector<uint64_t> wide;
        long id = -1;
        int typed = -1;         // of several types: its retyper (retypers), the beat its unit's
        std::vector<uint64_t> unit_beat;
    };

    // An outer output: its port, its unit (a chain's sink), its words per beat and beat; per
    // run its results, the head's firings per result (rate) and its pushes; its packer, at
    // d_out 1 none (snax_group.hpp)
    struct OuterOut
    {
        vp::IoMaster itf;
        std::string name;
        size_t unit;
        int words;
        std::vector<uint64_t> beat;
        uint32_t results = 0;
        uint32_t rate = 1;
        uint32_t pushes = 0;
        // with d_out above 1 one packer per channel, all pushing and sending together;
        // one channel without copies
        std::vector<SnaxPacker> packers = std::vector<SnaxPacker>(1);
        std::vector<uint64_t> words_out;    // the words a sending push moves
        int typed = -1;         // of several types: its retyper (retypers)
        std::vector<uint64_t> narrow;       // the beat it gives the writer, retyped
        std::vector<int> drain_parts;       // drained: its parts per type (empty: not drained)
        int part_words = 0;                 // drained: the words a part moves, B
        std::vector<uint64_t> reg;          // drained: the pushed beat, at the task's type
    };

    std::vector<OuterIn> in_itf;        // sized once, before any port is registered
    std::vector<OuterOut> out_itf;      // the same, in unit order: the start's JOBS order
    std::vector<std::vector<size_t>> unit_ins;   // per unit, its outer inputs (in_itf indices)
    // cycle_handler's, sized once: per unit whether its outer inputs have a beat and its outer
    // output room, its outer inputs' beats
    std::vector<bool> inputs, seeds, holds, halo_in, room;
    std::vector<std::vector<const uint64_t *>> outer;
    std::vector<uint32_t> fixed_t;      // per unit: its t, 0 from the start
    std::vector<int> bank_rows;         // per unit: its bank's rows R, 1 without
    std::vector<bool> carried;          // per unit: its seed is carried
    std::vector<bool> hold_beats;       // per unit: it holds without a bank, its HOLD_BEATS
    std::vector<uint32_t> carry_jobs;   // per unit: its CARRY, from the start
    std::vector<int> seed_parts;        // per unit: its held seed's parts P, 0 unheld
    std::vector<uint32_t> seed_jobs;    // per unit: its held seed's SEED_JOBS, from the start
    // per unit, its slots read from CSRs, each (slot, words), in CSR order
    std::vector<std::vector<std::pair<std::string, int>>> scalars;
    size_t scalar_words = 0;            // their words, summed: a start's last ones
    // the typed ports' retypers, per unit its own in port order, and each one's type this run
    std::vector<SnaxRetyper> retypers;
    std::vector<std::vector<size_t>> unit_typed;
    std::vector<uint32_t> task_types;
    std::vector<std::string> typed_names;
    uint32_t csr_base;
    SnaxGroupRule rule;
    SnaxGroupDatapaths data;
    int64_t first_fire;                 // the run's first and last head firing, for its done line
    int64_t last_fire;
    int line_class;                     // the class of the last class line in this run, -1 none

    // The snapshots' counters since boot: the busy cycles per class, and per unit (named as
    // in accelerator.json) its firings and its pushes
    int64_t total_classes[SnaxGroupRule::NB_CLASSES];
    std::vector<std::string> unit_names;
    std::vector<int> unit_copies;       // per unit: its copies, 1 without
    std::vector<int64_t> unit_firings;
    std::vector<int64_t> unit_pushes;
};


SnaxGroup::SnaxGroup(vp::ComponentConf &config)
    : vp::Component(config),
      props(&this->trace),
      cycle_event(this, &SnaxGroup::cycle_handler),
      sigs(this),
      sig_busy(*this, "busy", 1),
      sig_fire(*this, "fire", 1),
      sig_push(*this, "push", 1),
      sig_class(*this, "cycle_class", 3)
{
    this->traces.new_trace("trace", &this->trace, vp::DEBUG);
    this->ev.declare(this);

    std::vector<js::Config *> units = this->props.list_prop(this->get_js_config(), "units", "");
    if (units.empty())
    {
        this->trace.fatal("Property units: no unit\n");
    }

    // The outer ports, counted first: in_itf and out_itf are sized once. A name two units
    // give is one input, forked
    std::vector<std::string> in_names;
    size_t nb_out = 0;
    for (size_t k = 0; k < units.size(); k++)
    {
        std::string w = "units[" + std::to_string(k) + "]";
        for (js::Config *p : this->props.list_prop(units[k], "inputs", w))
        {
            std::string name = dynamic_cast<js::ConfigString *>(p) ? p->get_str() : "";
            if (!name.empty() && std::find(in_names.begin(), in_names.end(), name) ==
                in_names.end())
            {
                in_names.push_back(name);
            }
        }
        nb_out += !this->props.str_prop(units[k], "output", w).empty();
    }
    this->in_itf.resize(in_names.size());
    this->out_itf.resize(nb_out);

    std::vector<SnaxGroupRule::UnitCfg> cfgs;
    std::vector<std::string> names;
    std::vector<SnaxDatapathParams> params;
    std::vector<std::vector<int>> linked(units.size());     // per unit, its inputs left ""
    std::vector<std::vector<bool>> held_link(units.size()); // per unit and input: a held link's
    std::vector<int> outputs;
    std::vector<std::vector<int>> levels;   // per unit, its copy levels (none without)
    size_t at = 0;
    std::string described;
    for (size_t k = 0; k < units.size(); k++)
    {
        std::string w = "units[" + std::to_string(k) + "]";
        js::Config *u = units[k];
        std::string name = this->props.str_prop(u, "name", w);
        std::string datapath = this->props.str_prop(u, "datapath", w);
        SnaxDatapathParams p;
        p.lanes = this->props.int_prop(u, "lanes", w);
        std::vector<js::Config *> ins = this->props.list_prop(u, "inputs", w);
        std::vector<js::Config *> widths = this->props.list_prop(u, "in_widths", w);
        std::vector<js::Config *> signs = this->props.list_prop(u, "in_signed", w);
        if (widths.size() != ins.size() || signs.size() != ins.size())
        {
            this->trace.fatal("Property %s.in_widths, in_signed: one per input (%ld)\n",
                w.c_str(), ins.size());
        }
        this->unit_ins.emplace_back();
        int seed = this->props.int_prop(u, "seed", w);
        if (seed != -1 && seed != (int)ins.size() - 1)
        {
            this->trace.fatal("Property %s.seed: %d; a fold's seed is its last input (%ld), or "
                "-1\n", w.c_str(), seed, ins.size() - 1);
        }
        p.seed = seed != -1;
        js::Config *d_ins = u->get("d_in");
        std::vector<js::Config *> slices = d_ins ? this->props.as_list(d_ins, w + ".d_in")
            : std::vector<js::Config *>();
        if (d_ins && slices.size() != ins.size())
        {
            this->trace.fatal("Property %s.d_in: one per input (%ld)\n", w.c_str(), ins.size());
        }
        js::Config *bcasts = u->get("broadcast");
        std::vector<js::Config *> wired = bcasts ? this->props.as_list(bcasts, w + ".broadcast")
            : std::vector<js::Config *>();
        if (bcasts && wired.size() != ins.size())
        {
            this->trace.fatal("Property %s.broadcast: one per input (%ld)\n", w.c_str(),
                ins.size());
        }
        js::Config *holds = u->get("hold");
        std::vector<js::Config *> kept = holds ? this->props.as_list(holds, w + ".hold")
            : std::vector<js::Config *>();
        if (holds && kept.size() != ins.size())
        {
            this->trace.fatal("Property %s.hold: one per input (%ld)\n", w.c_str(), ins.size());
        }
        // NB (D217): a copied unit's levels, and per input and its output a beat map,
        // [strides..., lane] ([] on a link: copy-major)
        js::Config *copies_prop = u->get("copies");
        std::vector<int> copies;
        int nb_copies = 1;
        for (js::Config *c : copies_prop ? this->props.as_list(copies_prop, w + ".copies")
            : std::vector<js::Config *>())
        {
            copies.push_back(this->props.as_int(c, w + ".copies"));
            nb_copies *= copies.back();
            if (copies.back() < 1)
            {
                this->trace.fatal("Property %s.copies: a level of %d; each is 1 or more\n",
                    w.c_str(), copies.back());
            }
        }
        auto beat_of = [&](js::Config *b, const std::string &at) {
            std::vector<int> v;
            for (js::Config *x : this->props.as_list(b, at))
            {
                v.push_back(this->props.as_int(x, at));
            }
            if (!v.empty() && (copies.empty() || v.size() != copies.size() + 1))
            {
                this->trace.fatal("Property %s: %ld values; a copied unit's beat map is a stride "
                    "per copy level (%ld) and the lane's, or [] on a link\n", at.c_str(),
                    v.size(), copies.size());
            }
            return v;
        };
        js::Config *beats_prop = u->get("beats");
        std::vector<js::Config *> beat_list = beats_prop ? this->props.as_list(beats_prop,
            w + ".beats") : std::vector<js::Config *>();
        if ((!copies.empty() || beats_prop) && beat_list.size() != ins.size())
        {
            this->trace.fatal("Property %s.beats: one per input (%ld) on a copied unit, none "
                "without copies\n", w.c_str(), ins.size());
        }
        js::Config *out_beat_prop = u->get("out_beat");
        std::vector<int> out_beat = out_beat_prop ? beat_of(out_beat_prop, w + ".out_beat")
            : std::vector<int>();
        std::vector<SnaxCopyPort> copy_ins;
        this->unit_copies.push_back(nb_copies);
        levels.push_back(copies);
        js::Config *rows_prop = u->get("rows");
        p.rows = rows_prop ? this->props.as_int(rows_prop, w + ".rows") : 1;
        if (p.rows < 1)
        {
            this->trace.fatal("Property %s.rows: %d; a bank has one row or more\n", w.c_str(),
                p.rows);
        }
        js::Config *carry_prop = u->get("carry");
        bool carry = carry_prop && this->props.as_bool(carry_prop, w + ".carry");
        if (carry && seed == -1)
        {
            this->trace.fatal("Property %s.carry: true, but the unit has no seed; a carried "
                "port is a fold's seed: carry false, or give the unit its seed\n", w.c_str());
        }
        js::Config *parts_prop = u->get("seed_parts");
        int parts = parts_prop ? this->props.as_int(parts_prop, w + ".seed_parts") : 0;
        if (parts < 0 || (parts > 0 && (seed == -1 || carry || p.rows > 1)))
        {
            this->trace.fatal("Property %s.seed_parts: %d; a held seed is a seed in one part or "
                "more, not carried nor a bank's\n", w.c_str(), parts);
        }
        js::Config *ahead_prop = u->get("seed_ahead");
        bool ahead = ahead_prop && this->props.as_bool(ahead_prop, w + ".seed_ahead");
        if (ahead && parts < 1)
        {
            this->trace.fatal("Property %s.seed_ahead: true, but the seed is not held; only a "
                "held seed (seed_parts) is loaded ahead\n", w.c_str());
        }
        // NB (D237): a drained output's parts per type, its writer a part a beat
        std::vector<int> drain_parts;
        js::Config *drain_prop = u->get("drain_parts");
        for (js::Config *x : drain_prop ? this->props.as_list(drain_prop, w + ".drain_parts")
            : std::vector<js::Config *>())
        {
            drain_parts.push_back(this->props.as_int(x, w + ".drain_parts"));
            if (drain_parts.back() < 1)
            {
                this->trace.fatal("Property %s.drain_parts: a part count below 1\n", w.c_str());
            }
        }
        if (!drain_parts.empty() && (carry || p.rows > 1))
        {
            this->trace.fatal("Property %s.drain_parts: a drained output is not a bank's nor a "
                "carried unit's\n", w.c_str());
        }
        js::Config *hold_beats_prop = u->get("hold_beats");
        bool hold_beats = hold_beats_prop &&
            this->props.as_bool(hold_beats_prop, w + ".hold_beats");
        if (hold_beats && p.rows > 1)
        {
            this->trace.fatal("Property %s.hold_beats: true, but the unit has a bank of %d rows; "
                "a bank holds for its rows\n", w.c_str(), p.rows);
        }
        this->bank_rows.push_back(p.rows);
        this->carried.push_back(carry);
        this->seed_parts.push_back(parts);
        this->hold_beats.push_back(hold_beats);
        bool held = false;
        std::vector<int> in_at(ins.size(), -1);     // per input, its in_itf index (outer)
        for (size_t i = 0; i < ins.size(); i++)
        {
            std::string at_i = "[" + std::to_string(i) + "]";
            p.in_types.push_back({this->props.as_width(widths[i], w + ".in_widths" + at_i),
                this->props.as_bool(signs[i], w + ".in_signed" + at_i)});
            std::string port = dynamic_cast<js::ConfigString *>(ins[i]) ? ins[i]->get_str() : "";
            bool is_seed = p.seed && (int)i == seed;
            int d_in = d_ins ? this->props.as_int(slices[i], w + ".d_in[" + std::to_string(i) +
                "]") : 1;
            bool broadcast = bcasts && this->props.as_bool(wired[i], w + ".broadcast[" +
                std::to_string(i) + "]");
            bool hold = holds && this->props.as_bool(kept[i], w + ".hold[" + std::to_string(i) +
                "]");
            if (hold && (is_seed || !broadcast || (p.rows < 2 && !hold_beats) ||
                (hold_beats && port.empty())))
            {
                this->trace.fatal("Property %s.hold[%ld]: true, but a held input is a broadcast "
                    "input of a bank (rows above 1), outer or a held link's, or an outer one of "
                    "a hold_beats unit, never the seed\n", w.c_str(), i);
            }
            held = held || (hold && !port.empty());
            if (broadcast && ((port.empty() && !hold) || is_seed || p.lanes < 2))
            {
                this->trace.fatal("Property %s.broadcast[%ld]: true, but a broadcast is an input "
                    "of 2 lanes or more, outer or a held link's, not the seed\n", w.c_str(), i);
            }
            held_link[k].push_back(hold && port.empty());
            // the lanes its stream moves a beat: one for a broadcast, a seed its output's
            int lanes = broadcast ? 1 : is_seed ? snax_seed_lanes(datapath, p.lanes) : p.lanes;
            // a copied unit's: one copy's lanes at the datapath, its place in the beat by its
            // map (outer, or a fork link's), copy-major on a link (a held one's one lane)
            int elems = lanes, channels = 1;
            if (!copies.empty())
            {
                std::vector<int> beat = beat_of(beat_list[i], w + ".beats[" + std::to_string(i) +
                    "]");
                int inner = is_seed ? snax_seed_lanes(datapath, p.lanes) : p.lanes;
                copy_ins.push_back(snax_copy_port(copies, p.in_types.back(), inner, beat,
                    hold ? 1 : inner, hold));
                elems = copy_ins.back().elements();
                if (beat.empty() && !port.empty())
                {
                    this->trace.fatal("Property %s.beats[%ld]: [], but the input is outer; a "
                        "copied unit's outer input has its beat map\n", w.c_str(), i);
                }
                int per = 64 / (p.in_types.back().width * d_in);
                lanes = d_in > 1 ? per : elems;
                channels = d_in > 1 && elems % per == 0 ? elems / per : 1;
                if (d_in > 1 && elems % per)
                {
                    this->trace.fatal("Property %s.d_in[%ld]: %d; its beat of %d elements is not "
                        "whole slices of %d, one a channel\n", w.c_str(), i, d_in, elems, per);
                }
            }
            if ((d_in != 1 && d_in != 2 && d_in != 4 && d_in != 8) ||
                (d_in > 1 && (port.empty() || lanes * p.in_types.back().width * d_in != 64)))
            {
                this->trace.fatal("Property %s.d_in[%ld]: %d, must be 1, 2, 4 or 8, and above 1 "
                    "only on an outer input whose %d lanes of %d bits are 64 / d_in\n",
                    w.c_str(), i, d_in, lanes, p.in_types.back().width);
            }
            if (port.empty() && is_seed)
            {
                this->trace.fatal("Property %s.inputs[%ld]: \"\", but the seed is an outer "
                    "input (the streamer's)\n", w.c_str(), i);
            }
            if (port.empty())
            {
                linked[k].push_back(i);
                continue;
            }
            int words = d_in > 1 ? channels : copies.empty() ? snax_words(lanes,
                p.in_types.back()) : snax_beat_words(elems, p.in_types.back());
            int seed_parts = is_seed ? parts : 0;
            // NB (D226): a copied unit's held seed is its whole beat, its map's elements
            if (seed_parts > 0 && (d_in > 1 || words % seed_parts))
            {
                this->trace.fatal("Property %s.seed_parts: %d, but the seed's beat is %d words, "
                    "d_in %d; a held seed's parts split its words evenly, unsliced\n", w.c_str(),
                    seed_parts, words, d_in);
            }
            size_t x = std::find(in_names.begin(), in_names.end(), port) - in_names.begin();
            if (x < at)
            {
                // NB (D189): a forked input, alike on each of its units, none's seed
                OuterIn &o = this->in_itf[x];
                const SnaxType &t = p.in_types.back();
                if (is_seed || o.seed || hold || o.hold || o.words != words ||
                    o.slicers[0].d_in != d_in || o.broadcast != broadcast ||
                    o.copied != !copies.empty() || o.type.width != t.width ||
                    o.type.is_signed != t.is_signed || o.lanes != p.lanes ||
                    std::find(o.units.begin(), o.units.end(), k) != o.units.end())
                {
                    this->trace.fatal("Property %s.inputs[%ld]: \"%s\", an input of another "
                        "unit too, so a forked one, but not alike on both (type, lanes, d_in, "
                        "broadcast), a seed or held, or twice on one unit\n", w.c_str(), i,
                        port.c_str());
                }
                o.units.push_back(k);
                this->unit_ins.back().push_back(x);
                in_at[i] = x;
                continue;
            }
            OuterIn &o = this->in_itf[at];
            o.name = port;
            o.units = {k};
            o.seed = is_seed;
            // NB (D226): a held seed's reader moves one part a beat, its register the whole
            o.parts = seed_parts;
            o.reg.assign(seed_parts ? words : 0, 0);
            o.ahead = seed_parts && ahead;
            o.next.assign(o.ahead ? words : 0, 0);  // NB (D236): the next load's register
            o.words = seed_parts ? words / seed_parts : words;
            o.slicers.assign(channels, SnaxSlicer());
            for (SnaxSlicer &x : o.slicers)
            {
                x.d_in = d_in;
            }
            o.words_in.assign(channels, 0);
            o.copied = !copies.empty();
            // a sliced beat is its slices, one a channel: one word without copies; a held
            // seed's a part, its reader's
            o.beat.assign(seed_parts ? o.words : o.copied ? snax_beat_words(elems,
                p.in_types.back()) : d_in > 1 ? 1 : o.words, 0);
            o.broadcast = broadcast;
            o.hold = hold;
            o.type = p.in_types.back();
            o.lanes = p.lanes;
            o.wide.assign(broadcast && !o.copied ? snax_words(p.lanes, o.type) : 0, 0);
            this->new_master_port(port, &o.itf);
            in_at[i] = at;
            this->unit_ins.back().push_back(at++);
        }
        p.out_type = this->type_prop(u, "out_width", "out_signed", w);
        p.op_type = this->type_prop(u, "op_width", "op_signed", w);
        std::string op = this->props.str_prop(u, "op", w);
        p.op = -1;
        for (int i = 0; i < SNAX_NB_OPS; i++)
        {
            p.op = op == snax_op_names[i] ? i : p.op;
        }
        for (int i = 0; i < SNAX_NB_NAMED_OPS; i++)
        {
            p.op = op == snax_named_ops[i] ? SNAX_OP_AXPBY + i : p.op;
        }
        if (p.op == -1)
        {
            this->trace.fatal("Property %s.op: \"%s\", not an op (add, sub, mul, and, or, xor, "
                "min, max, axpby, axpbypcz, requant, threshold, iexp, recip, qmul, rqadd)\n",
                w.c_str(), op.c_str());
        }
        p.accumulate = this->props.bool_prop(u, "accumulate", w);
        p.reg_out = this->props.bool_prop(u, "reg_out", w);
        js::Config *stages_prop = u->get("stages");
        p.stages = stages_prop ? this->props.as_int(stages_prop, w + ".stages") : 0;
        // A baked slot: decimal, its bits; "" not baked
        auto baked = [&](const char *key, bool *has, uint64_t *bits) {
            std::string text = this->props.str_prop(u, key, w);
            if (text.empty())
            {
                return;
            }
            try
            {
                size_t used = 0;
                *bits = text[0] == '-' ? (uint64_t)std::stoll(text, &used)
                    : std::stoull(text, &used);
                *has = used == text.size();
            }
            catch (const std::exception &)
            {
                *has = false;
            }
            if (!*has)
            {
                this->trace.fatal("Property %s.%s: \"%s\", not a decimal integer\n", w.c_str(),
                    key, text.c_str());
            }
        };
        baked("k", &p.has_k, &p.k);
        baked("k1", &p.has_k1, &p.k1);
        baked("k2", &p.has_k2, &p.k2);
        baked("k3", &p.has_k3, &p.k3);
        baked("d", &p.has_d, &p.d);
        baked("lo", &p.has_lo, &p.lo);
        baked("hi", &p.has_hi, &p.hi);
        this->scalars.emplace_back();
        std::vector<js::Config *> slots = this->props.list_prop(u, "scalars", w);
        for (size_t i = 0; i < slots.size(); i++)
        {
            std::string at_i = w + ".scalars[" + std::to_string(i) + "]";
            std::vector<js::Config *> pair = this->props.as_list(slots[i], at_i);
            if (pair.size() != 2)
            {
                this->trace.fatal("Property %s: [slot, words]\n", at_i.c_str());
            }
            std::string slot = this->props.as_str(pair[0], at_i);
            int words = this->props.as_int(pair[1], at_i);
            const std::map<std::string, std::pair<bool *, bool *>> csr_slots = {
                {"k", {&p.has_k, &p.k_csr}}, {"k1", {&p.has_k1, &p.k1_csr}},
                {"k2", {&p.has_k2, &p.k2_csr}}, {"k3", {&p.has_k3, &p.k3_csr}},
                {"d", {&p.has_d, &p.d_csr}}, {"lo", {&p.has_lo, &p.lo_csr}},
                {"hi", {&p.has_hi, &p.hi_csr}}};
            auto at = csr_slots.find(slot);
            if (at == csr_slots.end() || *at->second.first || (words != 1 && words != 2))
            {
                this->trace.fatal("Property %s: [\"%s\", %d]: a slot k, k1, k2, k3, d, lo or hi "
                    "not baked, of 1 or 2 words\n", at_i.c_str(), slot.c_str(), words);
            }
            *at->second.first = true;
            *at->second.second = true;
            this->scalars.back().push_back({slot, words});
            this->scalar_words += words;
        }
        std::string why;
        p.copy = !copies.empty();
        std::unique_ptr<SnaxDatapath> dp = snax_datapath_new(datapath, p, &why);
        if (!dp)
        {
            this->trace.fatal("Property %s.datapath: %s: %s\n", w.c_str(), datapath.c_str(),
                why.c_str());
        }
        if (!copies.empty())
        {
            // NB (D217): one datapath per copy, all under the rule's one set of enables
            std::vector<std::unique_ptr<SnaxDatapath>> each;
            each.push_back(std::move(dp));
            for (int c = 1; c < nb_copies; c++)
            {
                each.push_back(snax_datapath_new(datapath, p, &why));
            }
            SnaxCopyPort out_port = snax_copy_port(copies, p.out_type,
                snax_seed_lanes(datapath, p.lanes), out_beat);
            dp.reset(new SnaxCopies(std::move(each), copy_ins, out_port));
        }
        SnaxGroupRule::UnitCfg c;
        c.latency = this->props.int_prop(u, "latency", w);
        c.ii = this->props.int_prop(u, "ii", w);
        c.span = this->props.int_prop(u, "span", w);
        c.seeded = p.seed;
        c.rows = p.rows;
        c.held = held;
        c.seed_parts = parts;
        c.seed_ahead = ahead;
        c.hold_beats = hold_beats;
        c.drain = !drain_parts.empty();
        if (hold_beats && !held)
        {
            this->trace.fatal("Property %s.hold_beats: true, but no input is held\n", w.c_str());
        }
        if (c.latency != dp->latency || c.ii != 1 || c.span != dp->span)
        {
            this->trace.fatal("Property %s.latency, ii, span: %d, %d, %d; %s is %d, 1, %d\n",
                w.c_str(), c.latency, c.ii, c.span, datapath.c_str(), dp->latency, dp->span);
        }
        if (c.span > 1 && this->unit_ins.back().size() > (p.seed ? 1u : 0u))
        {
            this->trace.fatal("Property %s.inputs: a unit of span %d reads its input in place: "
                "its input is a link, not a streamer's\n", w.c_str(), c.span);
        }
        cfgs.push_back(c);
        int t = this->props.int_prop(u, "t", w);
        if (t < 0)
        {
            this->trace.fatal("Property %s.t: %d, must be 0 or more\n", w.c_str(), t);
        }
        this->fixed_t.push_back(t);
        std::string out = this->props.str_prop(u, "output", w);
        if (!out.empty())
        {
            OuterOut &o = this->out_itf[outputs.size()];
            outputs.push_back(k);
            o.name = out;
            o.unit = k;
            o.words = dp->out_words;
            o.beat.assign(o.words, 0);
            int d = this->props.int_prop(u, "d_out", w);
            // a copied unit's packed beat: one packer per channel, each a slice of
            // 64 / (width x d) elements
            int channels = 1;
            if (!copies.empty() && d > 1)
            {
                int elems = snax_copy_port(copies, p.out_type, snax_seed_lanes(datapath,
                    p.lanes), out_beat).elements();
                int per = 64 / (p.out_type.width * d);
                channels = per >= 1 && per * p.out_type.width * d == 64 && elems % per == 0
                    ? elems / per : 0;
            }
            if ((d != 1 && d != 2 && d != 4 && d != 8) || (d > 1 && copies.empty() &&
                dp->out_words != 1) || channels == 0)
            {
                this->trace.fatal("Property %s.d_out: %d, must be 1, 2, 4 or 8, and above 1 "
                    "only on a one-word result (%d words) or a copied beat of whole slices\n",
                    w.c_str(), d, dp->out_words);
            }
            o.packers.assign(channels, SnaxPacker());
            for (SnaxPacker &x : o.packers)
            {
                x.d_out = d;
            }
            o.words_out.assign(channels, 0);
            o.words = d > 1 ? channels : o.words;
            // NB (D237): the writer moves B = words / P_0 a beat, the register the whole
            if (!drain_parts.empty() && (d > 1 || o.words % drain_parts[0]))
            {
                this->trace.fatal("Property %s.drain_parts: %d parts of a %d-word output; a "
                    "drained output is not packed and its widest type's parts split its words "
                    "evenly\n", w.c_str(), drain_parts[0], o.words);
            }
            o.drain_parts = drain_parts;
            o.part_words = drain_parts.empty() ? 0 : o.words / drain_parts[0];
            o.reg.assign(drain_parts.empty() ? 0 : o.words, 0);
        }
        else if (!drain_parts.empty())
        {
            this->trace.fatal("Property %s.drain_parts: the unit has no outer output; a drained "
                "output is a chain's sink's\n", w.c_str());
        }
        // NB (D231): its ports of several types, each through a retyper of the task's type
        this->unit_typed.emplace_back();
        std::string typed_text;
        js::Config *typed_prop = u->get("typed");
        std::vector<js::Config *> typed = typed_prop ? this->props.as_list(typed_prop,
            w + ".typed") : std::vector<js::Config *>();
        for (size_t j = 0; j < typed.size(); j++)
        {
            std::string at_j = w + ".typed[" + std::to_string(j) + "]";
            int i = this->props.int_prop(typed[j], "input", at_j);
            bool is_out = i == -1;
            OuterIn *oi = i >= 0 && i < (int)ins.size() && in_at[i] >= 0 ? &this->in_itf[in_at[i]]
                : nullptr;
            OuterOut *oo = is_out && !out.empty() ? &this->out_itf[outputs.size() - 1] : nullptr;
            if ((!oi && !oo) || (oi && (oi->seed || oi->broadcast || oi->hold || oi->typed >= 0 ||
                oi->slicers[0].d_in > 1)) || (oo && oo->packers[0].d_out > 1))
            {
                this->trace.fatal("Property %s.input: %d; a typed port is an outer input of the "
                    "unit (not the seed, a broadcast, held or sliced, once) or -1, its outer "
                    "output (not packed)\n", at_j.c_str(), i);
            }
            const SnaxType &type = oi ? p.in_types[i] : p.out_type;
            std::vector<SnaxType> types;
            bool is_signed = this->props.bool_prop(typed[j], "signed", at_j);
            for (js::Config *x : this->props.list_prop(typed[j], "widths", at_j))
            {
                types.push_back({this->props.as_width(x, at_j + ".widths"), is_signed});
            }
            std::vector<std::vector<int>> maps;
            if (!copies.empty())
            {
                for (js::Config *b : this->props.list_prop(typed[j], "beats", at_j))
                {
                    maps.push_back(beat_of(b, at_j + ".beats"));
                }
                if (maps.empty() || maps[0] != (oi ? beat_of(beat_list[i], w + ".beats") :
                    out_beat))
                {
                    this->trace.fatal("Property %s.beats: the first map is the port's own\n",
                        at_j.c_str());
                }
            }
            if (types.empty() || types[0].width != type.width || is_signed != type.is_signed)
            {
                this->trace.fatal("Property %s.widths, signed: the first type is the port's, %d "
                    "bits, signed %d\n", at_j.c_str(), type.width, (int)type.is_signed);
            }
            SnaxRetyper r;
            int lanes = oi ? p.lanes : snax_seed_lanes(datapath, p.lanes);
            std::string why = r.configure(types, maps, copies, lanes, oi ? oi->words : oo->words);
            if (!why.empty())
            {
                this->trace.fatal("Property %s: %s\n", at_j.c_str(), why.c_str());
            }
            if (oi)
            {
                oi->typed = this->retypers.size();
                oi->unit_beat.assign(oi->beat.size(), 0);
            }
            else
            {
                oo->typed = this->retypers.size();
                oo->narrow.assign(oo->words, 0);
            }
            // NB (D237): a drained typed output: P_t = ceil(w_t / B), each type's words w_t
            for (size_t t = 0; oo && !oo->drain_parts.empty() && t < types.size(); t++)
            {
                int wt = r.words_of(t), b = oo->part_words;
                if (oo->drain_parts.size() != types.size() ||
                    oo->drain_parts[t] != (wt + b - 1) / b || (wt % b && wt > b))
                {
                    this->trace.fatal("Property %s.drain_parts: one per type, type %ld's ceil(%d "
                        "words / %d) parts, its words a multiple of %d or fewer\n",
                        w.c_str(), (long)t, wt, b, b);
                }
            }
            this->unit_typed.back().push_back(this->retypers.size());
            this->typed_names.push_back(oi ? oi->name : oo->name);
            this->retypers.push_back(r);
            typed_text += ", " + this->typed_names.back() + " of " +
                std::to_string(types.size()) + " types";
        }
        this->data.units.push_back(std::move(dp));
        names.push_back(name);
        params.push_back(p);
        described += (described.empty() ? "" : ", ") + name + " (" + datapath + ", L " +
            std::to_string(c.latency) + ", span " + std::to_string(c.span) + typed_text + ")";
    }
    if (outputs.empty())
    {
        this->trace.fatal("Property units: no unit has an outer output (every output \"\"): "
            "each chain's sink has one\n");
    }

    // The links: edges from a unit's output into an input of another that is left ""
    std::vector<js::Config *> links = this->props.list_prop(this->get_js_config(), "links", "");
    std::vector<SnaxGroupRule::Link> edges;
    std::vector<std::vector<int>> fed(units.size());
    for (size_t k = 0; k < units.size(); k++)
    {
        fed[k].assign(params[k].in_types.size(), 0);
    }
    for (size_t i = 0; i < links.size(); i++)
    {
        std::string w = "links[" + std::to_string(i) + "]";
        SnaxGroupRule::Link e;
        int *ends[] = {&e.from, &e.to};
        const char *keys[] = {"from", "to"};
        for (int j = 0; j < 2; j++)
        {
            std::string name = this->props.str_prop(links[i], keys[j], w);
            *ends[j] = -1;
            for (size_t k = 0; k < names.size(); k++)
            {
                *ends[j] = names[k] == name ? (int)k : *ends[j];
            }
            if (*ends[j] == -1)
            {
                this->trace.fatal("Property %s.%s: \"%s\", no unit of the group\n", w.c_str(),
                    keys[j], name.c_str());
            }
        }
        e.to_input = this->props.int_prop(links[i], "to_input", w);
        e.depth = this->props.int_prop(links[i], "depth", w);
        js::Config *hold_prop = links[i]->get("hold");
        e.hold = hold_prop && this->props.as_bool(hold_prop, w + ".hold");
        if (e.depth < 0)
        {
            this->trace.fatal("Property %s.depth: %d, must be 0 or more\n", w.c_str(), e.depth);
        }
        const std::vector<int> &open = linked[e.to];
        bool is_open = false;
        for (int x : open)
        {
            is_open = is_open || x == e.to_input;
        }
        if (!is_open || fed[e.to][e.to_input]++)
        {
            this->trace.fatal("Property %s.to_input: %d; units[%d].inputs[%d] is not an input "
                "left \"\", or another link feeds it\n", w.c_str(), e.to_input, e.to, e.to_input);
        }
        if (e.hold != held_link[e.to][e.to_input] || (e.hold && e.depth < 1))
        {
            this->trace.fatal("Property %s.hold: %d, units[%d].hold[%d] %d, depth %d; a held "
                "link, a buffer of depth 1 or more, feeds a held input\n", w.c_str(), e.hold,
                e.to, e.to_input, (int)held_link[e.to][e.to_input], e.depth);
        }
        // NB (D197): a held link's beat is one lane, broadcast from the hold register
        const SnaxType &type = params[e.to].in_types[e.to_input];
        const int lanes = e.hold ? 1 : params[e.to].lanes;
        const SnaxDatapath *src = this->data.units[e.from].get();
        const SnaxDatapath *dst = this->data.units[e.to].get();
        // NB (D217): copy c of one unit to copy c of the next, copy-major, a buffer per copy
        const std::vector<int> &copied = levels[e.to];
        if (levels[e.from] != copied)
        {
            this->trace.fatal("Property %s: units[%d] and units[%d] are not copied alike; a link "
                "joins copy c of one unit to copy c of the next\n", w.c_str(), e.from, e.to);
        }
        int takes = e.hold && copied.empty() ? snax_words(1, type) : dst->in_words[e.to_input];
        if (src->out_words != takes)
        {
            this->trace.fatal("Property %s: the link carries %d words a beat, units[%d].inputs[%d] "
                "takes %d\n", w.c_str(), src->out_words, e.to, e.to_input, takes);
        }
        std::unique_ptr<SnaxDatapath> buffer;
        if (e.depth > 0)
        {
            SnaxDatapathParams b;
            b.in_types = {type};
            b.out_type = type;
            b.lanes = lanes;
            b.depth = e.depth;
            std::string why;
            buffer = snax_datapath_new("LinkBuffer", b, &why);
            if (!copied.empty())
            {
                std::vector<std::unique_ptr<SnaxDatapath>> each;
                each.push_back(std::move(buffer));
                for (int c = 1; c < this->unit_copies[e.to]; c++)
                {
                    each.push_back(snax_datapath_new("LinkBuffer", b, &why));
                }
                SnaxCopyPort side = snax_copy_port(copied, type, lanes, {});
                buffer.reset(new SnaxCopies(std::move(each), {side}, side));
            }
        }
        this->data.buffers.push_back(std::move(buffer));
        this->data.held.push_back({e.hold ? params[e.to].lanes : 0, type, !copied.empty()});
        edges.push_back(e);
        described += "; " + names[e.from] + " -> " + names[e.to] + " depth " +
            std::to_string(e.depth) + (e.hold ? " held" : "");
    }

    // The fork links: a forked input's beat through a buffer into an input left "" of a unit
    // further down a chain
    js::Config *fork_prop = this->get_js_config()->get("fork_links");
    std::vector<js::Config *> fork_links = fork_prop ? this->props.as_list(fork_prop,
        "fork_links") : std::vector<js::Config *>();
    std::vector<SnaxGroupRule::ForkLink> branches;
    std::vector<size_t> branch_in;      // per fork link, its forked input (in_itf index)
    for (size_t i = 0; i < fork_links.size(); i++)
    {
        std::string w = "fork_links[" + std::to_string(i) + "]";
        SnaxGroupRule::ForkLink e;
        std::string fork = this->props.str_prop(fork_links[i], "fork", w);
        std::string to = this->props.str_prop(fork_links[i], "to", w);
        size_t x = std::find_if(this->in_itf.begin(), this->in_itf.end(),
            [&](const OuterIn &o) { return o.name == fork; }) - this->in_itf.begin();
        e.to = std::find(names.begin(), names.end(), to) - names.begin();
        if (x == this->in_itf.size() || this->in_itf[x].seed || this->in_itf[x].hold ||
            e.to == (int)names.size())
        {
            this->trace.fatal("Property %s: fork \"%s\" to \"%s\": a fork link goes from an outer "
                "input of the group (not a seed, not held) to one of its units\n", w.c_str(),
                fork.c_str(), to.c_str());
        }
        const OuterIn &o = this->in_itf[x];
        e.to_input = this->props.int_prop(fork_links[i], "to_input", w);
        e.depth = this->props.int_prop(fork_links[i], "depth", w);
        bool is_open = false;
        for (int y : linked[e.to])
        {
            is_open = is_open || y == e.to_input;
        }
        if (!is_open || fed[e.to][e.to_input]++ || e.depth < 1)
        {
            this->trace.fatal("Property %s: to_input %d, depth %d; units[%d].inputs[%d] is not an "
                "input left \"\", or another link feeds it, or the depth is below 1\n", w.c_str(),
                e.to_input, e.depth, e.to, e.to_input);
        }
        const std::vector<size_t> &head_ins = this->unit_ins[o.units[0]];
        e.from_input = std::find(head_ins.begin(), head_ins.end(), x) - head_ins.begin();
        const SnaxType &type = params[e.to].in_types[e.to_input];
        int words = o.copied ? (int)o.beat.size() : o.broadcast ? snax_words(o.lanes, o.type)
            : o.words;
        if (o.type.width != type.width || o.type.is_signed != type.is_signed ||
            words != this->data.units[e.to]->in_words[e.to_input] || held_link[e.to][e.to_input])
        {
            this->trace.fatal("Property %s: the fork's beat is %d words of %d bits, "
                "units[%d].inputs[%d] takes %d of %d bits (not held)\n", w.c_str(), words,
                o.type.width, e.to, e.to_input, this->data.units[e.to]->in_words[e.to_input],
                type.width);
        }
        SnaxDatapathParams b;
        b.in_types = {type};
        b.out_type = type;
        // a copied fork's buffer holds the reader's beat as it comes, which its consumer's
        // map cuts
        b.lanes = o.copied ? (int)o.beat.size() * 64 / type.width : params[e.to].lanes;
        b.depth = e.depth;
        std::string why;
        this->data.fork_buffers.push_back(snax_datapath_new("LinkBuffer", b, &why));
        branches.push_back(e);
        branch_in.push_back(x);
        described += "; " + fork + " to " + to + " through " + std::to_string(e.depth);
    }
    // The halos: a unit's taps from one stream, its first tap's (an outer input or a link's),
    // through a HaloLink; the later taps are inputs left "" that the halo feeds
    js::Config *halo_prop = this->get_js_config()->get("halos");
    std::vector<js::Config *> halo_list = halo_prop ? this->props.as_list(halo_prop, "halos")
        : std::vector<js::Config *>();
    std::vector<SnaxGroupRule::Halo> halos;
    for (size_t h = 0; h < halo_list.size(); h++)
    {
        std::string w = "halos[" + std::to_string(h) + "]";
        SnaxGroupRule::Halo x;
        std::string to = this->props.str_prop(halo_list[h], "to", w);
        x.to = std::find(names.begin(), names.end(), to) - names.begin();
        x.held = this->props.int_prop(halo_list[h], "held", w);
        if (x.to == (int)names.size())
        {
            this->trace.fatal("Property %s.to: \"%s\", no unit of the group\n", w.c_str(),
                to.c_str());
        }
        for (js::Config *t : this->props.list_prop(halo_list[h], "taps", w))
        {
            x.taps.push_back(this->props.as_int(t, w + ".taps"));
        }
        const SnaxDatapathParams &p = params[x.to];
        int nb_in = p.in_types.size();
        if (!levels[x.to].empty())
        {
            this->trace.fatal("Property %s.to: \"%s\" is copied; a halo on a copied unit is not "
                "modelled yet: make the spatial maps around its lanes temporal "
                "(interchange_map), or drop the halo (unhalo_read)\n", w.c_str(), to.c_str());
        }
        bool ok = x.taps.size() >= 2 && x.held >= 1 && cfgs[x.to].span == 1 && p.rows == 1;
        for (size_t t = 0; ok && t < x.taps.size(); t++)
        {
            int j = x.taps[t];
            ok = j >= 0 && j < nb_in && j != (p.seed ? nb_in - 1 : -1) &&
                std::count(x.taps.begin(), x.taps.end(), j) == 1 &&
                p.in_types[j].width == p.in_types[x.taps[0]].width &&
                p.in_types[j].is_signed == p.in_types[x.taps[0]].is_signed;
            bool open = std::find(linked[x.to].begin(), linked[x.to].end(), j) !=
                linked[x.to].end();
            // a later tap is left "" and fed by nothing else; it takes the halo's tap
            ok = ok && (t == 0 || (open && !fed[x.to][j]++));
        }
        if (!ok)
        {
            this->trace.fatal("Property %s: taps of unit \"%s\", held %d: a halo gives two or more "
                "distinct inputs of one type, not the seed, of a unit of span 1 and no bank, the "
                "later ones left \"\" and fed by no link, H 1 or more\n", w.c_str(), to.c_str(),
                x.held);
        }
        int j0 = x.taps[0];
        bool from_link = std::find(linked[x.to].begin(), linked[x.to].end(), j0) !=
            linked[x.to].end();
        x.input = -1;
        if (!from_link)
        {
            // its outer source: its place among the unit's outer inputs
            size_t o = 0;
            for (int j = 0; j < j0; j++)
            {
                o += std::find(linked[x.to].begin(), linked[x.to].end(), j) == linked[x.to].end();
            }
            OuterIn &src = this->in_itf[this->unit_ins[x.to][o]];
            if (src.units.size() > 1 || src.seed || src.hold || src.broadcast)
            {
                this->trace.fatal("Property %s.taps[0]: the unit's input %d is forked, a seed, "
                    "held or a broadcast; a halo's stream is its own, W lanes a beat\n", w.c_str(),
                    j0);
            }
            src.halo = h;
            x.input = o;
        }
        else if (!fed[x.to][j0])
        {
            this->trace.fatal("Property %s.taps[0]: units[%d].inputs[%d] is \"\" and no link feeds "
                "it\n", w.c_str(), x.to, j0);
        }
        SnaxDatapathParams b;
        b.taps = x.taps.size();
        b.lanes = p.lanes;
        b.in_types = {p.in_types[j0]};
        b.out_type = p.in_types[j0];
        b.op_type = p.in_types[j0];
        std::string why;
        std::unique_ptr<SnaxDatapath> link = snax_datapath_new("HaloLink", b, &why);
        if (!link)
        {
            this->trace.fatal("Property %s: HaloLink: %s\n", w.c_str(), why.c_str());
        }
        for (int j : x.taps)
        {
            if (this->data.units[x.to]->in_words[j] != link->in_words[0])
            {
                this->trace.fatal("Property %s: the halo's beat is %d words, units[%d].inputs[%d] "
                    "takes %d\n", w.c_str(), link->in_words[0], x.to, j,
                    this->data.units[x.to]->in_words[j]);
            }
        }
        this->data.halo_links.push_back(std::move(link));
        halos.push_back(x);
        described += "; " + to + "'s halo of " + std::to_string(x.taps.size()) + " taps, H " +
            std::to_string(x.held) + (from_link ? " from its link" : " from its reader");
    }
    for (size_t k = 0; k < units.size(); k++)
    {
        for (int i : linked[k])
        {
            if (!fed[k][i])
            {
                this->trace.fatal("Property units[%ld].inputs[%d]: \"\", but no link feeds it\n",
                    k, i);
            }
        }
    }
    // the forks: an input of two or more units, or one with a fork link
    std::vector<std::vector<int>> forks;
    for (size_t x = 0; x < this->in_itf.size(); x++)
    {
        const OuterIn &o = this->in_itf[x];
        bool branched = std::find(branch_in.begin(), branch_in.end(), x) != branch_in.end();
        if (o.units.size() > 1 || branched)
        {
            for (size_t i = 0; i < branches.size(); i++)
            {
                branches[i].fork = branch_in[i] == x ? (int)forks.size() : branches[i].fork;
            }
            forks.emplace_back(o.units.begin(), o.units.end());
            described += "; " + o.name + " forked to";
            for (size_t k : o.units)
            {
                described += " " + names[k];
            }
        }
    }
    // a typed input is its own reader's alone
    for (size_t x = 0; x < this->in_itf.size(); x++)
    {
        const OuterIn &o = this->in_itf[x];
        if (o.typed >= 0 && (o.units.size() > 1 || o.halo >= 0 ||
            std::find(branch_in.begin(), branch_in.end(), x) != branch_in.end()))
        {
            this->trace.fatal("Property units: input %s is typed and forked or a halo's source; "
                "a typed input is its own reader's alone\n", o.name.c_str());
        }
    }
    this->task_types.assign(this->retypers.size(), 0);
    std::string refused = this->rule.configure(cfgs, edges, outputs, forks, branches, halos);
    if (!refused.empty())
    {
        this->trace.fatal("Property units, links: %s\n", refused.c_str());
    }
    this->data.wire(this->rule);
    this->inputs.assign(units.size(), true);
    this->seeds.assign(units.size(), true);
    this->holds.assign(units.size(), true);
    this->halo_in.assign(halos.size(), true);
    this->carry_jobs.assign(units.size(), 0);
    this->seed_jobs.assign(units.size(), 1);
    this->room.assign(units.size(), true);
    this->outer.assign(units.size(), {});
    for (size_t k = 0; k < units.size(); k++)
    {
        for (size_t i : this->unit_ins[k])
        {
            OuterIn &o = this->in_itf[i];
            this->outer[k].push_back(o.parts ? o.reg.data() : o.typed >= 0 ?
                o.unit_beat.data() : o.broadcast && !o.copied ? o.wide.data() : o.beat.data());
        }
    }
    this->csr_base = this->props.int_prop(this->get_js_config(), "csr_base", "");

    for (OuterOut &o : this->out_itf)
    {
        this->new_master_port(o.name, &o.itf);
    }
    this->ctrl_itf.set_req_meth(&SnaxGroup::ctrl_req);
    this->new_slave_port("ctrl", &this->ctrl_itf);
    this->new_master_port("busy", &this->busy_itf);
    this->mark_itf.set_sync_meth(&SnaxGroup::mark_sync);
    this->new_slave_port("mark", &this->mark_itf);
    this->unit_names = names;

    this->trace.msg(vp::Trace::LEVEL_DEBUG, "%s\n", described.c_str());
}


void SnaxGroup::reset(bool active)
{
    if (active)
    {
        this->rule.reset();
        this->first_fire = this->last_fire = -1;
        for (OuterOut &o : this->out_itf)
        {
            o.pushes = 0;
            o.results = 0;
            o.rate = 1;
            for (SnaxPacker &x : o.packers)
            {
                x.clear();
            }
        }
        for (OuterIn &o : this->in_itf)
        {
            for (SnaxSlicer &x : o.slicers)
            {
                x.clear();
            }
            o.word_id = -1;
        }
        this->line_class = -1;
        std::fill(std::begin(this->total_classes), std::end(this->total_classes), 0);
        this->unit_firings.assign(this->unit_names.size(), 0);
        this->unit_pushes.assign(this->unit_names.size(), 0);
    }
}


// The last snapshot, at the end of the simulation
void SnaxGroup::stop()
{
    this->snap(-1);
}


void SnaxGroup::mark_sync(vp::Block *__this, uint32_t mark)
{
    ((SnaxGroup *)__this)->snap(mark);
}


// The group's line, then one per unit in the order of the property units
void SnaxGroup::snap(int64_t mark)
{
    long cycle = (long)this->clock.get_cycles();
    this->ev.summary.msg(vp::Trace::LEVEL_INFO,
        "%ld snap mark=%ld busy=%ld stall_in=%ld stall_out=%ld flush=%ld\n", cycle, (long)mark,
        (long)this->total_classes[SnaxGroupRule::BUSY],
        (long)this->total_classes[SnaxGroupRule::STALL_IN],
        (long)this->total_classes[SnaxGroupRule::STALL_OUT],
        (long)this->total_classes[SnaxGroupRule::FLUSH]);
    for (size_t k = 0; k < this->unit_names.size(); k++)
    {
        this->ev.summary.msg(vp::Trace::LEVEL_INFO,
            "%ld snap mark=%ld unit=%s firings=%ld pushes=%ld copies=%d\n", cycle, (long)mark,
            this->unit_names[k].c_str(), (long)this->unit_firings[k],
            (long)this->unit_pushes[k], this->unit_copies[k]);
    }
}


SnaxType SnaxGroup::type_prop(js::Config *config, const char *width, const char *is_signed,
    const std::string &where)
{
    return {this->props.width_prop(config, width, where),
        this->props.bool_prop(config, is_signed, where)};
}


// A start: a JOBS per output, then the T of each unit with t 0, in unit order
vp::IoReqStatus SnaxGroup::ctrl_req(vp::Block *__this, vp::IoReq *req)
{
    SnaxGroup *_this = (SnaxGroup *)__this;
    int64_t cycle = _this->clock.get_cycles();

    size_t open = 0;
    for (uint32_t t : _this->fixed_t)
    {
        open += t == 0;
    }
    size_t nb_jobs = _this->out_itf.size();
    // ROWS, CARRY, SEED_JOBS, scalars, HOLD_BEATS, the types, per unit
    size_t unit_words = _this->scalar_words + _this->retypers.size();
    for (size_t k = 0; k < _this->fixed_t.size(); k++)
    {
        unit_words += (_this->bank_rows[k] > 1) + _this->carried[k] +
            (_this->seed_parts[k] > 0) + _this->hold_beats[k];
    }
    size_t words = nb_jobs + (open ? open : 1) + unit_words;
    if (!req->get_is_write() || req->get_size() != 4 * words)
    {
        _this->trace.force_warning("Unexpected access on ctrl (size: %ld, is_write: %d): a "
            "start is a write of %ld words, a JOBS per output and each fold's JOB_BEATS (or "
            "1), then each unit's ROWS, CARRY, SEED_JOBS, scalars', HOLD_BEATS and types\n",
            req->get_size(),
            req->get_is_write(), words);
        return vp::IO_REQ_INVALID;
    }
    uint32_t *w = (uint32_t *)req->get_data();
    std::vector<uint32_t> jobs(w, w + nb_jobs);
    std::vector<uint32_t> ts;
    size_t next = nb_jobs;
    for (uint32_t t : _this->fixed_t)
    {
        ts.push_back(t ? t : w[next++]);
    }
    if (!open && w[nb_jobs] != 1)
    {
        _this->trace.fatal("Start at cycle %ld: job_beats %u; no unit of the group takes one "
            "(1)\n", cycle, w[nb_jobs]);
    }
    next = nb_jobs + (open ? open : 1);
    std::vector<uint32_t> rows(_this->fixed_t.size(), 1), hold(_this->fixed_t.size(), 1);
    std::vector<uint32_t> types(_this->retypers.size(), 0);
    for (size_t k = 0; k < _this->scalars.size(); k++)
    {
        // NB (D191): a bank's ROWS, the rows a run uses
        if (_this->bank_rows[k] > 1)
        {
            rows[k] = w[next++];
            if (rows[k] < 1 || (int64_t)rows[k] > _this->bank_rows[k] ||
                (ts[k] && ts[k] % rows[k]))
            {
                _this->trace.fatal("Start at cycle %ld: unit %ld's ROWS %u; a bank of %d rows "
                    "uses 1 to %d, dividing its T %u\n", cycle, k, rows[k], _this->bank_rows[k],
                    _this->bank_rows[k], ts[k]);
            }
        }
        // the jobs a carried seed is given as 0
        if (_this->carried[k])
        {
            _this->carry_jobs[k] = w[next++];
        }
        // NB (D226): a held seed's SEED_JOBS, the jobs one load seeds
        if (_this->seed_parts[k] > 0)
        {
            _this->seed_jobs[k] = w[next++];
            if (_this->seed_jobs[k] < 1)
            {
                _this->trace.fatal("Start at cycle %ld: unit %ld's SEED_JOBS 0; a held seed's "
                    "load seeds one job or more\n", cycle, k);
            }
        }
        for (const std::pair<std::string, int> &slot : _this->scalars[k])
        {
            uint64_t bits = w[next] | (slot.second == 2 ? (uint64_t)w[next + 1] << 32 : 0);
            next += slot.second;
            _this->data.units[k]->set_scalar(slot.first, bits);
            _this->trace.msg(vp::Trace::LEVEL_DEBUG, "Start at cycle %ld: unit %ld's %s 0x%lx\n",
                cycle, k, slot.first.c_str(), bits);
        }
        // NB (D227): a unit without a bank keeps its held inputs HOLD_BEATS firings
        if (_this->hold_beats[k])
        {
            hold[k] = w[next++];
            if (hold[k] < 1)
            {
                _this->trace.fatal("Start at cycle %ld: unit %ld's HOLD_BEATS %u; it holds for 1 "
                    "firing or more\n", cycle, k, hold[k]);
            }
        }
        // NB (D231): each typed port's type, its <PORT>_TYPE, an index in its types
        for (size_t r : _this->unit_typed[k])
        {
            types[r] = w[next++];
            if (types[r] >= _this->retypers[r].types.size())
            {
                _this->trace.fatal("Start at cycle %ld: %s's type %u; it has %ld types\n",
                    cycle, _this->typed_names[r].c_str(), types[r],
                    (long)_this->retypers[r].types.size());
            }
        }
    }
    for (uint64_t n : _this->rule.firings_for(jobs, ts, rows))
    {
        if (n > UINT32_MAX)
        {
            _this->trace.fatal("Start at cycle %ld: a unit's firings are past 32 bits\n",
                cycle);
        }
    }

    // NB (D237): each drained output's parts at the task's type
    std::vector<uint32_t> drain(_this->fixed_t.size(), 0);
    for (const OuterOut &o : _this->out_itf)
    {
        if (!o.drain_parts.empty())
        {
            drain[o.unit] = o.drain_parts[o.typed >= 0 ? types[o.typed] : 0];
        }
    }
    switch (_this->rule.start(cycle, jobs, ts, rows, hold, _this->seed_jobs, drain))
    {
        case SnaxGroupRule::REFUSED:
            _this->trace.force_warning("Start (shell CSRs from %d) refused at cycle %ld: busy\n",
                _this->csr_base, cycle);
            return vp::IO_REQ_DENIED;

        case SnaxGroupRule::IGNORED:
            _this->trace.msg(vp::Trace::LEVEL_DEBUG,
                "Start at cycle %ld with JOBS or a T 0: ignored, not busy\n", cycle);
            return vp::IO_REQ_OK;

        default:
        {
            // per output, the head's firings per result (a list with several outputs)
            std::string rates;
            for (OuterOut &o : _this->out_itf)
            {
                o.results = _this->rule.firings_per_run[o.unit] / _this->rule.job_beats[o.unit] *
                    _this->rule.rows[o.unit];
                o.rate = _this->rule.count() / o.results;
                o.pushes = 0;
                for (SnaxPacker &x : o.packers)
                {
                    x.clear();
                }
                rates += (rates.empty() ? "" : ",") + std::to_string(o.rate);
            }
            _this->trace.msg(vp::Trace::LEVEL_DEBUG, "Start at cycle %ld: JOBS %u, %ld T\n", cycle,
                jobs[0], ts.size());
            _this->task_types = types;
            for (size_t r = 0; r < types.size(); r++)
            {
                _this->trace.msg(vp::Trace::LEVEL_DEBUG, "Start at cycle %ld: %s at type %u (%d "
                    "bits)\n", cycle, _this->typed_names[r].c_str(), types[r],
                    _this->retypers[r].types[types[r]].width);
            }
            _this->ev.events.msg(vp::Trace::LEVEL_INFO, "%ld start count=%u rate=%s\n",
                (long)cycle, _this->rule.count(), rates.c_str());
            _this->first_fire = _this->last_fire = -1;
            for (OuterIn &o : _this->in_itf)
            {
                for (SnaxSlicer &x : o.slicers)
                {
                    x.clear();
                }
                o.word_id = -1;
            }
            _this->line_class = -1;
            if (_this->busy_itf.is_bound())
            {
                _this->busy_itf.sync(true);
            }
            if (!_this->cycle_event.is_enqueued())
            {
                _this->cycle_event.enqueue(1);
            }
            return vp::IO_REQ_OK;
        }
    }
}


bool SnaxGroup::probe(vp::IoMaster &port, bool is_write)
{
    this->beat_req.init();
    this->beat_req.set_size(0);
    this->beat_req.set_is_write(is_write);
    return port.req(&this->beat_req) == vp::IO_REQ_OK;
}


void SnaxGroup::move(vp::IoMaster &port, bool is_write, uint64_t *beat, int words)
{
    this->beat_req.init();
    this->beat_req.set_size(8 * words);
    this->beat_req.set_is_write(is_write);
    this->beat_req.set_data((uint8_t *)beat);
    if (port.req(&this->beat_req) != vp::IO_REQ_OK)
    {
        this->trace.fatal("A beat refused after its probe\n");
    }
}


// One busy cycle: probe every outer port, step the rule, move what it says, run the datapaths
void SnaxGroup::cycle_handler(vp::Block *__this, vp::ClockEvent *event)
{
    SnaxGroup *_this = (SnaxGroup *)__this;
    int64_t cycle = _this->clock.get_cycles();

    if (_this->rule.busy(cycle))
    {
        std::vector<bool> &inputs = _this->inputs, &seeds = _this->seeds, &holds = _this->holds;
        std::fill(inputs.begin(), inputs.end(), true);
        std::fill(seeds.begin(), seeds.end(), true);
        std::fill(holds.begin(), holds.end(), true);
        // a sliced input's beat is its slicer's word, not the reader's; a forked one's is each
        // of its units'; a halo's source's goes to the rule apart
        for (OuterIn &o : _this->in_itf)
        {
            bool there = o.slicers[0].d_in > 1 ? o.slicers[0].full : _this->probe(o.itf, false);
            if (o.halo >= 0)
            {
                _this->halo_in[o.halo] = there;
                continue;
            }
            std::vector<bool> &has = o.seed ? seeds : o.hold ? holds : inputs;
            for (size_t k : o.units)
            {
                has[k] = there && has[k];
            }
        }
        // A push the packer keeps needs no room at the writer: only a sending one asks it
        for (OuterOut &o : _this->out_itf)
        {
            bool last = o.pushes + 1 == o.results;
            _this->room[o.unit] = !o.packers[0].sending(last) || _this->probe(o.itf, true);
        }

        const SnaxGroupRule::Step &step = _this->rule.step(cycle, inputs, seeds, holds,
            _this->halo_in, _this->room);
        _this->total_classes[step.cls]++;
        for (size_t k = 0; k < step.units.size(); k++)
        {
            _this->unit_firings[k] += step.units[k].fire;
            _this->unit_pushes[k] += step.units[k].push;
        }
        size_t first = _this->rule.topological().front();
        const SnaxGroupRule::UnitStep &head = step.units[first];
        bool pushed = false;
        for (const OuterOut &o : _this->out_itf)
        {
            pushed = pushed || step.units[o.unit].push;
        }
        _this->sigs.set(_this->sig_busy, 1);
        _this->sigs.set(_this->sig_fire, head.fire);
        _this->sigs.set(_this->sig_push, pushed);
        _this->sigs.set(_this->sig_class, step.cls + 1);
        snax_class_line(_this->ev.beats, &_this->line_class, step.cls,
            snax_group_class_names[step.cls], cycle);

        // The beats of each unit that fires, its outer inputs in port order (outer); a forked
        // input's once, when its units fire (together). A sliced input pops on that
        // firing (a seed's on its take, a held input's on its row's first firing), its slice
        // the beat, then takes the reader's word when its slicer was empty or that was its last
        // pop. A broadcast's beat goes to all its unit's lanes. A held input's beat stays until
        // its next take: the register of its element's width that keeps it for the row. A
        // halo's source moves (or pops) on the halo's pop: its fill's and its firings' loads
        // while the stream has beats, none in the flush. A held seed's beat moves on the
        // rule's pop, one part into its register, which the unit reads on every job's first
        // firing.
        std::string beats, values;
        bool traced = _this->ev.beats.get_active();
        for (OuterIn &o : _this->in_itf)
        {
            size_t k = o.units[0];
            bool moved = o.halo >= 0 ? step.halos[o.halo].pop : o.parts ? step.units[k].pop
                : o.seed ? step.units[k].seed : o.hold ? step.units[k].take : step.units[k].fire;
            bool sliced = o.slicers[0].d_in > 1;
            bool open = sliced && o.slicers[0].open(moved);
            o.id = -1;
            if (moved && sliced)
            {
                // channel ch's slice, 64 / d_in bits, at bit ch * 64 / d_in of the beat
                const int bits = 64 / o.slicers[0].d_in;
                std::fill(o.beat.begin(), o.beat.end(), 0);
                for (size_t ch = 0; ch < o.slicers.size(); ch++)
                {
                    snax_lane_set(o.beat.data(), bits, ch, o.slicers[ch].pop());
                }
                o.id = o.word_id;
            }
            else if (moved)
            {
                _this->move(o.itf, false, o.beat.data(), o.words);
                o.id = snax_arg_get(&_this->beat_req, SNAX_ARG_TAG) == SNAX_TAG_BEAT
                    ? (long)snax_arg_get(&_this->beat_req, SNAX_ARG_ID) : -1L;
            }
            // NB (D236): ahead, the swap makes the next load's register the seed, before this
            // cycle's pop writes the load after it
            if (o.ahead && step.units[k].swap)
            {
                o.reg = o.next;
            }
            // NB (D226): a held seed's part p fills words [p k, (p + 1) k) of its register
            // (ahead, of the next load's)
            if (moved && o.parts)
            {
                std::copy(o.beat.begin(), o.beat.end(), (o.ahead ? o.next : o.reg).begin() +
                    step.units[k].part * o.words);
            }
            // NB (D192): a carried seed's beat is taken every job, its value 0 before CARRY
            if (moved && o.seed && _this->carried[k] && step.units[k].job < _this->carry_jobs[k])
            {
                std::fill(o.beat.begin(), o.beat.end(), 0);
            }
            if (moved && o.broadcast && !o.copied)   // a copied unit's map broadcasts
            {
                snax_broadcast(o.beat.data(), o.lanes, o.type, o.wide.data());
            }
            if (moved && o.typed >= 0)
            {
                _this->retypers[o.typed].widen(o.beat.data(), _this->task_types[o.typed],
                    o.unit_beat.data());
            }
            if (open && _this->probe(o.itf, false))
            {
                _this->move(o.itf, false, o.words_in.data(), o.words_in.size());
                for (size_t ch = 0; ch < o.slicers.size(); ch++)
                {
                    o.slicers[ch].take(o.words_in[ch]);
                }
                o.word_id = snax_arg_get(&_this->beat_req, SNAX_ARG_TAG) == SNAX_TAG_BEAT
                    ? (long)snax_arg_get(&_this->beat_req, SNAX_ARG_ID) : -1L;
            }
        }
        // the head's firing lists every outer input of its own; a seed not taken in it as -1
        for (size_t i : _this->unit_ins[first])
        {
            const OuterIn &o = _this->in_itf[i];
            if (traced && head.fire)
            {
                snax_join(beats, std::to_string(o.id));
                snax_join(values, o.parts ? snax_words_text(o.reg.data(), o.reg.size())
                    : snax_words_text(o.beat.data(), o.beat.size()));
            }
        }
        if (head.fire)
        {
            if (traced)
            {
                _this->ev.beats.msg(vp::Trace::LEVEL_INFO, "%ld fire n=%u b=%s value=%s\n",
                    (long)cycle, _this->rule.firings() - 1, beats.c_str(), values.c_str());
            }
            _this->trace.msg(vp::Trace::LEVEL_TRACE, "Fire %u\n", _this->rule.firings() - 1);
            if (_this->first_fire == -1)
            {
                _this->first_fire = cycle;
            }
            _this->last_fire = cycle;
        }

        _this->data.cycle(step, _this->outer);
        // NB (D237): a drained output sends part p of its register, words [p B, (p + 1) B),
        // before a push loads it again
        for (OuterOut &o : _this->out_itf)
        {
            const SnaxGroupRule::UnitStep &st = step.units[o.unit];
            if (!o.drain_parts.empty() && st.drain)
            {
                _this->move(o.itf, true, o.reg.data() + st.dpart * o.part_words, o.part_words);
                if (_this->ev.beats.get_active())
                {
                    _this->ev.beats.msg(vp::Trace::LEVEL_INFO, "%ld drain part=%d value=%s\n",
                        (long)cycle, st.dpart, snax_words_text(o.reg.data() + st.dpart *
                        o.part_words, o.part_words).c_str());
                }
            }
        }
        // Each output's push; with several outputs its line names its unit
        for (OuterOut &o : _this->out_itf)
        {
            if (!step.units[o.unit].push)
            {
                continue;
            }
            const std::vector<uint64_t> &result = _this->data.out(o.unit);
            std::vector<uint64_t> &out = o.beat;
            std::copy(result.begin(), result.end(), out.begin());
            if (o.typed >= 0)
            {
                // the writer's beat at the task's type: the unit's widest one, retyped
                _this->retypers[o.typed].narrow(result.data(), _this->task_types[o.typed],
                    o.narrow.data());
                std::copy(o.narrow.begin(), o.narrow.end(), out.begin());
            }
            bool last = o.pushes + 1 == o.results;
            if (!o.drain_parts.empty())
            {
                o.reg = out;    // NB (D237): kept, sent a part a beat from the next cycle
            }
            else if (o.packers[0].d_out == 1)
            {
                _this->move(o.itf, true, out.data(), o.words);
            }
            else
            {
                // channel ch packs the beat's slice ch, 64 / d_out bits; all send together
                const int bits = 64 / o.packers[0].d_out;
                bool sent = false;
                for (size_t ch = 0; ch < o.packers.size(); ch++)
                {
                    sent = o.packers[ch].push(snax_lane_get(out.data(), bits, ch), last,
                        &o.words_out[ch]);
                }
                if (sent)
                {
                    _this->move(o.itf, true, o.words_out.data(), o.words_out.size());
                }
            }
            if (_this->ev.beats.get_active())
            {
                std::string text = snax_words_text(out.data(), out.size());
                std::string unit = _this->out_itf.size() > 1 ? " unit=" +
                    _this->unit_names[o.unit] : "";
                uint32_t from = o.pushes * o.rate;
                _this->ev.beats.msg(vp::Trace::LEVEL_INFO,
                    "%ld push n=%u first=%u last=%u value=%s%s\n", (long)cycle, o.pushes,
                    from, from + o.rate - 1, text.c_str(), unit.c_str());
            }
            o.pushes++;
        }
        if (step.end)
        {
            if (_this->trace.get_active())
            {
                _this->trace.msg(vp::Trace::LEVEL_DEBUG, "%s\n", _this->rule.run_line().c_str());
            }
            _this->ev.events.msg(vp::Trace::LEVEL_INFO,
                "%ld done firings=%u first=%ld last=%ld\n", (long)cycle, _this->rule.firings(),
                (long)_this->first_fire, (long)_this->last_fire);
            if (_this->ev.summary.get_active())
            {
                _this->ev.summary.msg(vp::Trace::LEVEL_INFO, "%ld %s\n", (long)cycle,
                    _this->rule.run_line().c_str());
            }
            if (_this->busy_itf.is_bound())
            {
                _this->busy_itf.sync(false);
            }
            for (SnaxSignal *s : {&_this->sig_busy, &_this->sig_fire, &_this->sig_push,
                &_this->sig_class})
            {
                _this->sigs.set_from(*s, 0, cycle + 1);
            }
        }
    }

    // Every busy cycle, so it always runs before the streamer's step
    if (_this->rule.busy(cycle + 1))
    {
        _this->cycle_event.enqueue(1);
    }
}


extern "C" vp::Component *gv_new(vp::ComponentConf &config)
{
    return new SnaxGroup(config);
}
