// Copyright 2026 KU Leuven.
// Licensed under the Apache License, Version 2.0, see LICENSE for details.
// SPDX-License-Identifier: Apache-2.0

// SnaxGroupRule (snax/snax_group.hpp) against the shared group cases
// (README.md): each case gives the group (its units, head first, with their
// datapath, L, II, span, T and outer inputs; its links, the edges the rule
// takes, each into the input after its consumer's outer ones but its seed,
// which stays last, as SnaxGroup numbers a unit's inputs; its forks and outputs; a JOBS per output), the
// start and, per cycle, the outer inputs' valid (a forked input's once) and
// each outer output's ready, then per unit whether it fires and gives (pushes a result into its
// link or the outer output), per buffer its occupancy after the cycle, and
// whether the group is busy. The tb steps the rule with them and compares
// every cycle and the run line at the end of each run, whose classes must add
// up to the run's busy cycles in the file. It also runs the group's datapaths
// with the rule's enables (snax_group.hpp's SnaxGroupDatapaths, as the
// component does) on a dot product of int64, beat i of a and b the head's i-th
// firing's, and checks each result the last unit pushes against its job's sum:
// the case's own data when it has some (lanes, data a, data b, sums), else 4
// lanes of a_of and b_of and the sum of each job's products. A case with dout
// D packs the outer output D to a word (snax_group.hpp's SnaxPacker): the
// rule's outer room is the packer's, each cycle's word sent is compared, and
// the words sent against the case's words, push n's result taken as -(n + 1).
// A case with din I D slices outer input I D to a word (snax_group.hpp's
// SnaxSlicer): its V column is its reader's valid, the rule sees the slicer's
// full, each cycle's word taken is compared, and the slices popped from each
// whole word, put back low first, must give that word. A seeded Mac alone
// runs its datapath too: 4 lanes of int8 a and b into int32, its seed
// of 4 int32 lanes, each job's result seed + its products; a or b sliced to one
// lane a pop is a broadcast, each slice given to the 4 lanes by
// snax_broadcast, as SnaxGroup does. A fork case of bicg's one pass
// (vmul -> sum and mac, A forked to vmul.a and mac.a) runs its datapaths on 4
// lanes of int8 A, p and r into int32: each row's q = A p from the sum (its
// seed added when seeded) and s = A^T r from the Mac, r_i given to every
// lane (its seed added when seeded). A bank (rows R) with its b held,
// alone or as the fork's Mac, runs its datapath on r held a row: each
// result is the bank row its giving firing wrote, its sums worked out here;
// seeded, each row of a job starts from the seed beat its first firing
// took, int32 lanes seed_of(n * 4 + l) for the n-th beat taken. A case of
// atax's one group (vmul -> sum -> a held link -> a banked Mac, mac.a A
// again from its own reader or through a fork buffer) runs its datapaths on
// 4 lanes of int8 A and x: each t from the sum against its row of A x, each
// bank row against y = A^T t, t broadcast from the link's hold register.
// A dot case whose head holds b without a bank (hold_beats H) takes b on the
// rule's take and keeps it for H firings, one value to all lanes: its data b
// has one value a take, each job's sum over a * its b.
// A forkbuf line is a fork link (the case's occupancy columns after the
// links'); a unit's inputs are its outer ones but its seed, its fork links',
// its links' in line order (a join's), then its seed. A halo line is a halo
// (the case's load columns after the occupancies): an outer source's valid
// goes to step() apart from its unit's inputs, a sliced source pops on the
// halo's pop, and each cycle's load is compared. A copy case (copies, lanes, beat, feed and
// result lines) runs each unit as a SnaxCopies, a datapath per copy routed by the beat maps,
// its links a buffer per copy, each outer input its fed beats (a sliced one through a slicer
// per channel), and compares each push with its result beat. A port of several types (dtypes,
// tbeat and task lines) goes through its SnaxRetyper at the task's type: its feed and result
// beats are of that type, the unit's beats of its widest. A unit with
// parts P and seed_jobs F holds its seed: each cycle's pop of a part is
// compared (the case's pop columns), and a seeded Mac alone fills a register
// from the parts, part p the words [p w / P, (p + 1) w / P) of the seed's w,
// load m's seed seed_of(m * 4 + l), and starts each job from it: job j's
// result must be load j / F's seed + its products. With ahead 1 the parts go
// into a second register, which the rule's swap makes the seed (before that
// cycle's pop). A unit with drain P drains its output in P parts: each cycle's
// part sent is compared (the case's drain columns).
//
//   tb CASE...
//
// Exit 1 on any difference.

#include <algorithm>
#include <cstdio>
#include <map>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "snax_datapath.hpp"
#include "snax_group.hpp"
#include "../tb_common.hpp"


struct UnitLine
{
    std::string name, datapath;
    SnaxGroupRule::UnitCfg cfg;
    uint32_t t = 1;
    int inputs = 0;     // outer inputs
    bool seed = false;  // the last of them is a fold's seed, one beat per job
    std::vector<int> hold;  // the held ones among them
    uint32_t hold_beats = 1;    // without a bank: its HOLD_BEATS H (cfg.hold_beats)
    uint32_t seed_jobs = 1; // a held seed's (cfg.seed_parts > 0) SEED_JOBS: jobs a load
    uint32_t drain = 0;     // a drained output's parts (cfg.drain)
};

struct CycleLine
{
    std::vector<int> valid;     // the outer inputs', unit by unit, a forked one once
    std::vector<int> ready;     // each outer output's
    std::vector<int> fire, give;    // per unit
    std::vector<int> occupancy;     // per buffer
    std::vector<int> loads;         // per halo, a load
    std::vector<int> took;          // with din: per sliced input, a word taken from its reader
    std::vector<int> pops;          // with parts: per held seed, a part popped
    std::vector<int> drains;        // with drain: per drained output, a part sent
    int sent = 0;                   // with dout: a word went to the writer
    int busy = 0;
    int lineno = 0;
};

struct Case
{
    std::string name;
    std::vector<UnitLine> units;
    std::vector<SnaxGroupRule::Link> links;
    std::vector<std::vector<std::pair<int, int>>> forks;   // per fork, its (unit, input)s
    std::vector<SnaxGroupRule::ForkLink> fork_links;        // forkbuf lines
    std::vector<SnaxGroupRule::Halo> halos;                 // halo lines
    std::vector<int> outputs;           // the outputs' units, in the order of jobs and R
    std::vector<uint32_t> jobs = {1};   // one per output
    std::vector<std::vector<int>> place;    // per unit and outer input, its V column
    int64_t start_cycle = -1;
    std::string start_result;
    std::vector<std::string> expects;
    std::vector<CycleLine> cycles;
    int lanes = 0;                      // 0: no data of its own
    std::vector<int64_t> a, b, sums;    // a and b element i * lanes + l, a job's sum each
    int dout = 1;                       // the outer output's results per word (packer)
    std::vector<uint64_t> words;        // with dout: the words the packer sends
    std::vector<std::pair<int, int>> din;   // per sliced input: its index and its pops a word
    // copies: the group's levels, per unit its lanes and types (lanes lines), each
    // outer port's beat map (strides..., lane), each outer input's beats and each output's
    // pushes, element by element
    struct Types
    {
        bool set = false;
        int lanes = 1;
        std::vector<SnaxType> in;
        SnaxType out = {64, true}, at = {64, true};
        int op = SNAX_OP_ADD;
    };
    std::vector<int> copies;
    std::vector<Types> types;
    std::map<std::pair<int, int>, std::vector<int>> beat_in;    // (unit, outer input)
    std::map<int, std::vector<int>> beat_out;
    std::map<std::pair<int, int>, std::vector<int64_t>> feeds;
    std::map<int, std::vector<int64_t>> results;
    // ports of several types, (unit, outer input J or -1 the output): their types, widest
    // first, each narrower type's beat map (by its index), and the task's type
    std::map<std::pair<int, int>, std::vector<SnaxType>> dtypes;
    std::map<std::pair<int, int>, std::map<int, std::vector<int>>> tbeats;
    std::map<std::pair<int, int>, int> task;
};

// A dtype's element type, NumPy's name; width 0 when it is none
static SnaxType dtype_of(const std::string &name)
{
    bool is_signed = name.rfind("int", 0) == 0;
    std::string bits = name.substr(is_signed ? 3 : name.rfind("uint", 0) == 0 ? 4 : name.size());
    int width = bits.empty() ? 0 : atoi(bits.c_str());
    return {width == 8 || width == 16 || width == 32 || width == 64 ? width : 0, is_signed};
}

static int unit_index(const Case &c, const std::string &name)
{
    for (size_t k = 0; k < c.units.size(); k++)
    {
        if (c.units[k].name == name)
        {
            return k;
        }
    }
    return -1;
}

static std::vector<std::string> fields(const std::string &line, char sep)
{
    std::vector<std::string> out;
    std::string part;
    std::istringstream ss(line);
    while (std::getline(ss, part, sep))
    {
        out.push_back(part);
    }
    return out;
}

static bool int64s(std::istringstream &ss, std::vector<int64_t> &v)
{
    long long x;
    while (ss >> x)
    {
        v.push_back(x);
    }
    return ss.eof() && !v.empty();
}

static std::vector<int> ints(const std::string &text)
{
    std::istringstream ss(text);
    std::vector<int> v;
    int x;
    while (ss >> x)
    {
        v.push_back(x);
    }
    return v;
}

// Each unit's outer inputs as V columns, unit by unit in port order, a forked input at its
// first member's (README.md); the number of columns
// The units whose seed is held (parts P), in unit order: the pop columns
static std::vector<size_t> held_seeds(const Case &c)
{
    std::vector<size_t> out;
    for (size_t k = 0; k < c.units.size(); k++)
    {
        if (c.units[k].cfg.seed_parts > 0)
        {
            out.push_back(k);
        }
    }
    return out;
}

// The units whose output is drained (drain P), in unit order: the drain columns
static std::vector<size_t> drained(const Case &c)
{
    std::vector<size_t> out;
    for (size_t k = 0; k < c.units.size(); k++)
    {
        if (c.units[k].cfg.drain)
        {
            out.push_back(k);
        }
    }
    return out;
}

static int valid_columns(Case &c)
{
    c.place.assign(c.units.size(), {});
    int at = 0;
    for (size_t k = 0; k < c.units.size(); k++)
    {
        for (int i = 0; i < c.units[k].inputs; i++)
        {
            int col = -1;
            for (const std::vector<std::pair<int, int>> &f : c.forks)
            {
                for (size_t m = 1; m < f.size(); m++)
                {
                    if (f[m] == std::make_pair((int)k, i) && f[0].first < (int)k)
                    {
                        col = c.place[f[0].first][f[0].second];
                    }
                }
            }
            c.place[k].push_back(col >= 0 ? col : at++);
        }
    }
    return at;
}

static bool parse(const std::string &path, Case &c)
{
    std::ifstream in(path);
    if (!in)
    {
        fprintf(stderr, "%s: cannot open\n", path.c_str());
        return false;
    }
    c.name = tb_base_of(path);
    bool in_cycles = false;
    std::string raw;
    int lineno = 0;
    while (std::getline(in, raw))
    {
        lineno++;
        std::string line = raw.substr(0, raw.find('#'));
        std::istringstream ss(line);
        std::string key;
        if (!(ss >> key))
        {
            continue;
        }
        bool ok = true;
        if (in_cycles)
        {
            // V... READY | F G | F G ... | OCC... | BUSY
            std::vector<std::string> cols = fields(line, '|');
            size_t buffers = c.fork_links.size();
            for (const SnaxGroupRule::Link &e : c.links)
            {
                buffers += e.depth > 0;
            }
            size_t held = held_seeds(c).size(), nb_drained = drained(c).size();
            size_t want = 2 + c.units.size() + (buffers ? 1 : 0) + (c.halos.empty() ? 0 : 1) +
                (c.din.empty() ? 0 : 1) + (held ? 1 : 0) + (nb_drained ? 1 : 0) +
                (c.dout > 1 ? 1 : 0);
            CycleLine l;
            l.lineno = lineno;
            ok = cols.size() == want;
            if (ok)
            {
                std::vector<int> head = ints(cols[0]);
                int nb_out = c.outputs.empty() ? 1 : c.outputs.size();
                ok = (int)head.size() == valid_columns(c) + nb_out;
                if (ok)
                {
                    l.valid.assign(head.begin(), head.end() - nb_out);
                    l.ready.assign(head.end() - nb_out, head.end());
                }
                for (size_t k = 0; ok && k < c.units.size(); k++)
                {
                    std::vector<int> fg = ints(cols[1 + k]);
                    ok = fg.size() == 2;
                    if (ok)
                    {
                        l.fire.push_back(fg[0]);
                        l.give.push_back(fg[1]);
                    }
                }
                if (ok && buffers)
                {
                    l.occupancy = ints(cols[1 + c.units.size()]);
                    ok = l.occupancy.size() == buffers;
                }
                if (ok && !c.halos.empty())
                {
                    l.loads = ints(cols[1 + c.units.size() + (buffers ? 1 : 0)]);
                    ok = l.loads.size() == c.halos.size();
                }
                if (ok && !c.din.empty())
                {
                    l.took = ints(cols[1 + c.units.size() + (buffers ? 1 : 0) +
                        (c.halos.empty() ? 0 : 1)]);
                    ok = l.took.size() == c.din.size();
                }
                if (ok && held)
                {
                    l.pops = ints(cols[1 + c.units.size() + (buffers ? 1 : 0) +
                        (c.halos.empty() ? 0 : 1) + (c.din.empty() ? 0 : 1)]);
                    ok = l.pops.size() == held;
                }
                if (ok && nb_drained)
                {
                    l.drains = ints(cols[1 + c.units.size() + (buffers ? 1 : 0) +
                        (c.halos.empty() ? 0 : 1) + (c.din.empty() ? 0 : 1) + (held ? 1 : 0)]);
                    ok = l.drains.size() == nb_drained;
                }
                if (ok && c.dout > 1)
                {
                    std::vector<int> sent = ints(cols[cols.size() - 2]);
                    ok = sent.size() == 1;
                    l.sent = ok ? sent[0] : 0;
                }
                std::vector<int> busy = ints(cols.back());
                ok = ok && busy.size() == 1;
                l.busy = ok ? busy[0] : 0;
            }
            c.cycles.push_back(l);
        }
        else if (key == "unit")
        {
            // unit NAME DATAPATH latency L ii N span S t T inputs I [seed 1] [rows R]
            // [hold_beats H] [hold J]... [parts P seed_jobs F [ahead 1]] [drain P]
            UnitLine u;
            std::string k1, k2, k3, k4, k5, k6;
            ok = (bool)(ss >> u.name >> u.datapath >> k1 >> u.cfg.latency >> k2 >> u.cfg.ii >> k3
                >> u.cfg.span >> k4 >> u.t >> k5 >> u.inputs) && k1 == "latency" && k2 == "ii" &&
                k3 == "span" && k4 == "t" && k5 == "inputs" && snax_datapaths().count(u.datapath);
            int seeded = 0;
            while (ok && ss >> k6)
            {
                int x = 0;
                ok = (bool)(ss >> x);
                if (k6 == "seed")
                {
                    seeded = x;
                    ok = ok && (seeded == 0 || seeded == 1) && (!seeded || u.inputs >= 1);
                }
                else if (k6 == "rows")
                {
                    u.cfg.rows = x;
                    ok = ok && x >= 1;
                }
                else if (k6 == "hold")
                {
                    u.hold.push_back(x);
                    ok = ok && x >= 0 && x < u.inputs;
                }
                else if (k6 == "parts")
                {
                    u.cfg.seed_parts = x;
                    ok = ok && x >= 1;
                }
                else if (k6 == "seed_jobs")
                {
                    u.seed_jobs = x;
                    ok = ok && x >= 1;
                }
                else if (k6 == "ahead")
                {
                    u.cfg.seed_ahead = x == 1;
                    ok = ok && (x == 0 || x == 1);
                }
                else if (k6 == "drain")
                {
                    u.drain = x;
                    u.cfg.drain = true;
                    ok = ok && x >= 1;
                }
                else if (k6 == "hold_beats")
                {
                    u.hold_beats = x;
                    u.cfg.hold_beats = true;
                    ok = ok && x >= 1;
                }
                else
                {
                    ok = false;
                }
            }
            u.seed = seeded;
            u.cfg.seeded = seeded;
            u.cfg.held = !u.hold.empty();
            ok = ok && (u.hold.empty() || u.cfg.rows > 1 || u.cfg.hold_beats);
            for (int j : u.hold)
            {
                ok = ok && !(u.seed && j == u.inputs - 1);
            }
            c.units.push_back(u);
        }
        else if (key == "link")
        {
            // link FROM TO depth D [hold]
            std::string from, to, k1, k2;
            int depth;
            SnaxGroupRule::Link e;
            e.from = e.to = -1;
            ok = (bool)(ss >> from >> to >> k1 >> depth) && k1 == "depth" && depth >= 0;
            if (ok && ss >> k2)
            {
                e.hold = k2 == "hold";
                ok = e.hold && !(ss >> k2);
            }
            for (size_t k = 0; k < c.units.size(); k++)
            {
                e.from = c.units[k].name == from ? (int)k : e.from;
                e.to = c.units[k].name == to ? (int)k : e.to;
            }
            ok = ok && e.from != -1 && e.to != -1;
            if (ok)
            {
                e.depth = depth;     // its to_input once every line is read
                c.links.push_back(e);
            }
        }
        else if (key == "jobs")
        {
            // jobs J...: one per output
            uint32_t j;
            c.jobs.clear();
            while (ss >> j)
            {
                c.jobs.push_back(j);
            }
            ok = ss.eof() && !c.jobs.empty();
        }
        else if (key == "fork")
        {
            // fork U.I U.I ...: outer input I of each unit U, one reader's
            std::string member;
            std::vector<std::pair<int, int>> f;
            while (ok && ss >> member)
            {
                size_t dot = member.find('.');
                int k = -1;
                for (size_t x = 0; dot != std::string::npos && x < c.units.size(); x++)
                {
                    k = c.units[x].name == member.substr(0, dot) ? (int)x : k;
                }
                int i = k >= 0 ? atoi(member.c_str() + dot + 1) : -1;
                ok = k >= 0 && i >= 0 && i < c.units[k].inputs;
                f.push_back({k, i});
            }
            ok = ok && !f.empty();
            c.forks.push_back(f);
        }
        else if (key == "forkbuf")
        {
            // forkbuf F TO depth D: fork F's beat through a buffer of depth D into unit TO
            std::string to, k1;
            SnaxGroupRule::ForkLink e;
            e.to = -1;
            ok = (bool)(ss >> e.fork >> to >> k1 >> e.depth) && k1 == "depth" && e.fork >= 0 &&
                e.fork < (int)c.forks.size();
            for (size_t k = 0; k < c.units.size(); k++)
            {
                e.to = c.units[k].name == to ? (int)k : e.to;
            }
            ok = ok && e.to != -1;
            if (ok)
            {
                e.from_input = c.forks[e.fork][0].second;
                c.fork_links.push_back(e);
            }
        }
        else if (key == "halo")
        {
            // halo U input J held H | halo U link held H
            std::string to, k1, k2;
            SnaxGroupRule::Halo h;
            h.to = -1;
            ok = (bool)(ss >> to >> k1);
            if (ok && k1 == "input")
            {
                ok = (bool)(ss >> h.input) && h.input >= 0;
            }
            else
            {
                ok = ok && k1 == "link";
            }
            ok = ok && ss >> k2 >> h.held && k2 == "held" && h.held >= 1;
            for (size_t k = 0; k < c.units.size(); k++)
            {
                h.to = c.units[k].name == to ? (int)k : h.to;
            }
            ok = ok && h.to != -1 && (h.input < 0 || h.input < c.units[h.to].inputs);
            if (ok)
            {
                c.halos.push_back(h);
            }
        }
        else if (key == "outputs")
        {
            // outputs U...: the sinks, in the order of jobs and the R columns
            std::string name;
            while (ok && ss >> name)
            {
                int k = -1;
                for (size_t x = 0; x < c.units.size(); x++)
                {
                    k = c.units[x].name == name ? (int)x : k;
                }
                ok = k >= 0;
                c.outputs.push_back(k);
            }
            ok = ok && !c.outputs.empty();
        }
        else if (key == "start")
        {
            ok = (bool)(ss >> c.start_cycle >> c.start_result) &&
                (c.start_result == "taken" || c.start_result == "ignored" ||
                 c.start_result == "refused");
        }
        else if (key == "expect")
        {
            std::string rest;
            std::getline(ss, rest);
            size_t first = rest.find_first_not_of(' ');
            size_t last = rest.find_last_not_of(" \t\r");
            c.expects.push_back(first == std::string::npos ? "" : rest.substr(first, last - first + 1));
        }
        else if (key == "lanes" && c.copies.empty()) { ok = (bool)(ss >> c.lanes) && c.lanes > 0; }
        else if (key == "data")
        {
            std::string name;
            ok = (bool)(ss >> name) && (name == "a" || name == "b") &&
                int64s(ss, name == "a" ? c.a : c.b);
        }
        else if (key == "sums") { ok = int64s(ss, c.sums); }
        else if (key == "dout") { ok = (bool)(ss >> c.dout) && (c.dout == 2 || c.dout == 4 || c.dout == 8); }
        else if (key == "din")
        {
            // din I D, I an outer input in the V columns' order
            int i, d, nb_in = valid_columns(c);
            ok = (bool)(ss >> i >> d) && i >= 0 && i < nb_in && (d == 2 || d == 4 || d == 8) &&
                (c.din.empty() || c.din.back().first < i);
            if (ok)
            {
                c.din.push_back({i, d});
            }
        }
        else if (key == "words")
        {
            std::string w;
            while (ok && ss >> w)
            {
                c.words.push_back(std::stoull(w, nullptr, 0));
            }
        }
        else if (key == "copies")
        {
            // copies C...: the group's levels, outermost first
            int x;
            while (ss >> x)
            {
                c.copies.push_back(x);
                ok = ok && x >= 1;
            }
            ok = ok && ss.eof() && !c.copies.empty();
        }
        else if (key == "lanes" && !c.copies.empty())
        {
            // lanes U W in T... out T at T [op OP]
            std::string name, k1, t;
            Case::Types x;
            ok = (bool)(ss >> name >> x.lanes >> k1) && k1 == "in" && x.lanes >= 1;
            while (ok && ss >> t && t != "out")
            {
                x.in.push_back(dtype_of(t));
                ok = x.in.back().width > 0;
            }
            std::string to, k2, at;
            ok = ok && t == "out" && ss >> to >> k2 >> at && k2 == "at";
            x.out = dtype_of(to);
            x.at = dtype_of(at);
            ok = ok && x.out.width && x.at.width && !x.in.empty();
            std::string k3, op;
            if (ok && ss >> k3)
            {
                ok = k3 == "op" && ss >> op;
                x.op = -1;
                for (int i = 0; i < SNAX_NB_OPS; i++)
                {
                    x.op = op == snax_op_names[i] ? i : x.op;
                }
                ok = ok && x.op >= 0;
            }
            int k = unit_index(c, name);
            ok = ok && k >= 0;
            if (ok)
            {
                c.types.resize(c.units.size());
                x.set = true;
                c.types[k] = x;
            }
        }
        else if (key == "beat")
        {
            // beat U in J S... lane L | beat U out S... lane L
            std::string name, dir, w;
            int j = -1;
            ok = (bool)(ss >> name >> dir) && (dir == "in" || dir == "out");
            if (ok && dir == "in")
            {
                ok = (bool)(ss >> j);
            }
            std::vector<int> v;
            while (ok && ss >> w && w != "lane")
            {
                v.push_back(atoi(w.c_str()));
            }
            int lane = -1;
            ok = ok && w == "lane" && ss >> lane && lane >= 0 && v.size() == c.copies.size();
            v.push_back(lane);
            int k = unit_index(c, name);
            ok = ok && k >= 0 && (dir == "out" || (j >= 0 && j < c.units[k].inputs));
            if (ok && dir == "in")
            {
                c.beat_in[{k, j}] = v;
            }
            else if (ok)
            {
                c.beat_out[k] = v;
            }
        }
        else if (key == "dtypes" || key == "tbeat" || key == "task")
        {
            // dtypes U in J T... | dtypes U out T...; tbeat U in J K S... lane L | tbeat U out
            // K S... lane L; task U in J K | task U out K
            std::string name, dir, w;
            int j = -1;
            ok = (bool)(ss >> name >> dir) && (dir == "in" || dir == "out") && !c.copies.empty();
            if (ok && dir == "in")
            {
                ok = (bool)(ss >> j) && j >= 0;
            }
            int k = unit_index(c, name);
            ok = ok && k >= 0 && j < c.units[k].inputs;
            std::pair<int, int> port = {k, j};
            if (ok && key == "dtypes")
            {
                std::vector<SnaxType> &v = c.dtypes[port];
                while (ok && ss >> w)
                {
                    v.push_back(dtype_of(w));
                    ok = v.back().width > 0;
                }
                ok = ok && v.size() >= 2;
            }
            else if (ok && key == "tbeat")
            {
                int t = -1, lane = -1;
                std::vector<int> v;
                ok = (bool)(ss >> t) && t >= 1;
                while (ok && ss >> w && w != "lane")
                {
                    v.push_back(atoi(w.c_str()));
                }
                ok = ok && w == "lane" && ss >> lane && lane >= 0 && v.size() == c.copies.size();
                v.push_back(lane);
                if (ok)
                {
                    c.tbeats[port][t] = v;
                }
            }
            else if (ok)
            {
                ok = (bool)(ss >> c.task[port]) && c.task[port] >= 0;
            }
        }
        else if (key == "feed")
        {
            // feed U J V...: outer input J's beats, element by element
            std::string name;
            int j = -1;
            ok = (bool)(ss >> name >> j);
            int k = unit_index(c, name);
            ok = ok && k >= 0 && j >= 0 && j < c.units[k].inputs &&
                int64s(ss, c.feeds[{k, j}]);
        }
        else if (key == "result")
        {
            // result U V...: its pushes, element by element
            std::string name;
            ok = (bool)(ss >> name);
            int k = unit_index(c, name);
            ok = ok && k >= 0 && int64s(ss, c.results[k]);
        }
        else if (key == "cycles") { in_cycles = true; }
        else { ok = false; }
        if (!ok)
        {
            fprintf(stderr, "%s:%d: cannot read \"%s\"\n", path.c_str(), lineno, raw.c_str());
            return false;
        }
    }
    if (c.units.empty())
    {
        fprintf(stderr, "%s: no unit\n", path.c_str());
        return false;
    }
    valid_columns(c);
    // A unit's inputs: its outer ones but its seed, then its fork links', then its links' in
    // line order (a join's), then its seed
    for (size_t k = 0; k < c.units.size(); k++)
    {
        int next = c.units[k].inputs - (int)c.units[k].seed;
        for (SnaxGroupRule::ForkLink &e : c.fork_links)
        {
            e.to_input = e.to == (int)k ? next++ : e.to_input;
        }
        for (SnaxGroupRule::Link &e : c.links)
        {
            e.to_input = e.to == (int)k ? next++ : e.to_input;
        }
    }
    size_t nb_out = c.outputs.empty() ? 1 : c.outputs.size();
    if (c.jobs.size() != nb_out)
    {
        fprintf(stderr, "%s: %zu jobs, one per output (%zu)\n", path.c_str(), c.jobs.size(),
            nb_out);
        return false;
    }
    // a head with b held for H firings has one b a take (H beats of a)
    size_t per_b = c.units.empty() || !c.units[0].cfg.hold_beats ? 1
        : (size_t)c.units[0].hold_beats;
    if ((c.lanes || !c.a.empty() || !c.b.empty() || !c.sums.empty()) &&
        (!c.lanes || c.a.size() != c.b.size() * per_b * (per_b > 1 ? c.lanes : 1) ||
         c.a.size() % c.lanes || c.sums.size() != c.jobs[0]))
    {
        fprintf(stderr, "%s: lanes, data a, data b and sums do not fit (a JOBS of sums)\n",
            path.c_str());
        return false;
    }
    return true;
}

// The dot product the data check runs without data of the case's own: 4 lanes of int64, a
// head of two outer inputs
static const int LANES = 4;

static int64_t a_of(int i) { return (i * 7) % 13 - 6; }
static int64_t b_of(int i) { return (i * 5) % 11 - 5; }

// The group's datapaths for the dot shape: the head's two inputs a and b, the next unit's
// one the link; nullptr when the case is not a dot (no data check then)
static std::unique_ptr<SnaxGroupDatapaths> dot_datapaths(const Case &c, const SnaxGroupRule &rule)
{
    const SnaxType i64 = {64, true};
    if (!c.copies.empty() || c.units.size() != 2 || c.units[0].inputs != 2 ||
        c.units[1].inputs != 0 ||
        c.links.size() != 1 || c.links[0].from != 0)
    {
        return nullptr;
    }
    auto g = std::unique_ptr<SnaxGroupDatapaths>(new SnaxGroupDatapaths());
    for (size_t k = 0; k < c.units.size(); k++)
    {
        SnaxDatapathParams p;
        p.in_types.assign(k == 0 ? 2 : 1, i64);
        p.lanes = c.lanes ? c.lanes : LANES;
        p.op = c.units[k].datapath == "SimdLanes" ? SNAX_OP_MUL : SNAX_OP_ADD;
        // a SimdLanes at L > 0 pipelines its result over L registers (stages)
        p.stages = c.units[k].datapath == "SimdLanes" ? c.units[k].cfg.latency : 0;
        std::string why;
        g->units.push_back(snax_datapath_new(c.units[k].datapath, p, &why));
        if (!g->units.back())
        {
            return nullptr;
        }
    }
    SnaxDatapathParams p;
    p.in_types = {i64};
    p.lanes = c.lanes ? c.lanes : LANES;
    p.depth = c.links[0].depth;
    std::string why;
    g->buffers.push_back(c.links[0].depth ? snax_datapath_new("LinkBuffer", p, &why) : nullptr);
    g->wire(rule);
    return g;
}

// The seeded Mac's check: lanes of int8 a and b, its seed and its output int32, a seed per job
static const SnaxType MAC_IN = {8, true}, MAC_OUT = {32, true};

static int64_t seed_of(int i) { return (i * 37) % 101 - 50; }

// A seeded Mac alone, a its first input, b its second, the seed its third: its datapath;
// nullptr when the case is not one, or slices its seed or an input to more than one lane (a
// sliced a or b is a broadcast)
static std::unique_ptr<SnaxGroupDatapaths> mac_datapaths(const Case &c, const SnaxGroupRule &rule)
{
    if (c.units.size() != 1 || c.units[0].datapath != "Mac" || !c.units[0].seed ||
        c.units[0].inputs != 3 || c.units[0].cfg.rows > 1 || !c.links.empty() || c.lanes)
    {
        return nullptr;
    }
    for (const std::pair<int, int> &x : c.din)
    {
        if (x.first == 2 || 64 / x.second != MAC_IN.width)
        {
            return nullptr;
        }
    }
    SnaxDatapathParams p;
    p.in_types = {MAC_IN, MAC_IN, MAC_OUT};
    p.op_type = p.out_type = MAC_OUT;
    p.lanes = LANES;
    p.seed = true;
    std::string why;
    auto g = std::unique_ptr<SnaxGroupDatapaths>(new SnaxGroupDatapaths());
    g->units.push_back(snax_datapath_new("Mac", p, &why));
    if (!g->units.back())
    {
        return nullptr;
    }
    g->wire(rule);
    return g;
}

// bicg's one pass: 4 lanes of int8 A, p and r into int32, the sum's seed one int32
// a row, the Mac's 4 int32 lanes once
static const SnaxType I8 = {8, true}, I32 = {32, true};

static int64_t p_of(int l) { return (l * 3) % 7 - 3; }
static int64_t r_of(int i) { return (i * 5) % 9 - 4; }

// The fork shape: vmul (SimdLanes, a b) -> sum (TreeAccumulate, seeded or not) and mac (Mac,
// a b, seeded or not), A forked to vmul.a and mac.a: its datapaths; nullptr when the case is
// not one
static std::unique_ptr<SnaxGroupDatapaths> fork_datapaths(const Case &c, const SnaxGroupRule &rule)
{
    std::vector<std::pair<int, int>> a = {{0, 0}, {2, 0}};
    if (c.units.size() != 3 || c.units[0].datapath != "SimdLanes" || c.units[0].inputs != 2 ||
        c.units[1].datapath != "TreeAccumulate" || c.units[1].inputs != (int)c.units[1].seed ||
        c.units[2].datapath != "Mac" || c.units[2].inputs != 2 + (int)c.units[2].seed ||
        c.links.size() != 1 || c.links[0].from != 0 || c.links[0].to != 1 ||
        c.forks.size() != 1 || c.forks[0] != a || !c.din.empty() || c.dout != 1)
    {
        return nullptr;
    }
    auto g = std::unique_ptr<SnaxGroupDatapaths>(new SnaxGroupDatapaths());
    SnaxDatapathParams p[3];
    p[0].in_types = {I8, I8};
    p[0].op = SNAX_OP_MUL;
    p[1].in_types = {I32};
    p[2].in_types = {I8, I8};
    for (int k = 0; k < 3; k++)
    {
        p[k].lanes = LANES;
        p[k].op_type = p[k].out_type = I32;
        p[k].seed = c.units[k].seed;
        p[k].rows = c.units[k].cfg.rows;
        if (p[k].seed)
        {
            p[k].in_types.push_back(I32);
        }
        std::string why;
        g->units.push_back(snax_datapath_new(c.units[k].datapath, p[k], &why));
        if (!g->units.back())
        {
            return nullptr;
        }
    }
    SnaxDatapathParams b;
    b.in_types = {I32};
    b.out_type = I32;
    b.lanes = LANES;
    b.depth = c.links[0].depth;
    std::string why;
    g->buffers.push_back(b.depth ? snax_datapath_new("LinkBuffer", b, &why) : nullptr);
    g->wire(rule);
    return g;
}

// A bank's sums as the tb works them out, R rows of LANES int32 lanes, and its
// held r, r_of(n) for the n-th row taken: a firing adds a * r into row fired mod R,
// starting it on its job's first R firings (seeded, from the seed beat taken then:
// seed_of(n * LANES + l) for the n-th); a result is the row the last firing wrote
struct BankModel
{
    int rows = 1;
    uint32_t t = 1;
    bool seeded = false;
    uint32_t fired = 0, taken = 0, seeds = 0;
    int last = 0;
    int64_t r = 0;
    std::vector<std::vector<int64_t>> s;

    BankModel(int rows, uint32_t t, bool seeded) : rows(rows), t(t), seeded(seeded),
        s(rows, std::vector<int64_t>(LANES, 0)) {}

    // the seed beat the next seeded firing takes, its int32 lanes
    std::vector<uint64_t> seed_beat() const
    {
        std::vector<uint64_t> w(snax_words(LANES, {32, true}), 0);
        for (int lane = 0; lane < LANES; lane++)
        {
            snax_lane_set(w.data(), 32, lane, seed_of(this->seeds * LANES + lane));
        }
        return w;
    }

    // r for this cycle: taken anew on a row's first firing
    int64_t held(bool take)
    {
        return take ? r_of(this->taken) : this->r;
    }

    void fire(bool take, const std::vector<int64_t> &a)
    {
        if (take)
        {
            this->r = r_of(this->taken++);
        }
        int row = this->fired % this->rows;
        bool first = this->fired % this->t < (uint32_t)this->rows;
        for (int lane = 0; lane < LANES; lane++)
        {
            int64_t from = !first ? this->s[row][lane] : this->seeded
                ? seed_of(this->seeds * LANES + lane) : 0;
            this->s[row][lane] = from + a[lane] * this->r;
        }
        this->seeds += first && this->seeded;
        this->last = row;
        this->fired++;
    }
};

// A banked Mac alone (rows above 1, b held, seeded or not, nothing sliced): its datapath;
// nullptr when the case is not one
static std::unique_ptr<SnaxGroupDatapaths> bank_datapaths(const Case &c, const SnaxGroupRule &rule)
{
    if (c.units.size() != 1 || c.units[0].datapath != "Mac" || c.units[0].cfg.rows < 2 ||
        c.units[0].inputs != 2 + (int)c.units[0].seed || c.units[0].hold != std::vector<int>{1} ||
        !c.links.empty() || c.lanes || !c.din.empty() || c.dout != 1)
    {
        return nullptr;
    }
    SnaxDatapathParams p;
    p.in_types = {I8, I8};
    p.op_type = p.out_type = I32;
    p.lanes = LANES;
    p.rows = c.units[0].cfg.rows;
    p.seed = c.units[0].seed;
    if (p.seed)
    {
        p.in_types.push_back(I32);
    }
    std::string why;
    auto g = std::unique_ptr<SnaxGroupDatapaths>(new SnaxGroupDatapaths());
    g->units.push_back(snax_datapath_new("Mac", p, &why));
    if (!g->units.back())
    {
        return nullptr;
    }
    g->wire(rule);
    return g;
}

// A bank's result against the model: false, with why, on a lane that differs
static bool bank_result(const BankModel &m, const std::vector<uint64_t> &out, std::string *why)
{
    for (int lane = 0; lane < LANES; lane++)
    {
        int64_t got = (int64_t)snax_lane_cast(snax_lane_get(out.data(), I32.width, lane), I32,
            {64, true});
        if (got != m.s[m.last][lane])
        {
            *why = "row " + std::to_string(m.last) + " lane " + std::to_string(lane) + " is " +
                std::to_string(got) + ", the bank's sum " + std::to_string(m.s[m.last][lane]);
            return false;
        }
    }
    return true;
}

// atax's one group: vmul (SimdLanes mul, A and x) -> sum (TreeAccumulate, t = A x a row) ->
// a held link -> mac (a bank of ROWS rows, y = A^T t), t broadcast to mac.b's lanes; mac.a
// A again from its own reader, or the fork's beat through a buffer. 4 lanes of int8 A and x,
// t and y int32 (an int8 x int32 Mac); nullptr when the case is not one
static std::unique_ptr<SnaxGroupDatapaths> atax_datapaths(const Case &c, const SnaxGroupRule &rule)
{
    bool one_read = c.fork_links.size() == 1;
    int mac_inputs = one_read ? 0 : 1;
    if (c.units.size() != 3 || c.units[0].datapath != "SimdLanes" || c.units[0].inputs != 2 ||
        c.units[1].datapath != "TreeAccumulate" || c.units[1].inputs != 0 ||
        c.units[2].datapath != "Mac" || c.units[2].inputs != mac_inputs ||
        c.units[2].cfg.rows < 2 || c.units[2].seed || c.links.size() != 2 ||
        c.links[0].from != 0 || c.links[0].to != 1 || c.links[1].from != 1 ||
        c.links[1].to != 2 || !c.links[1].hold || !c.din.empty() || c.dout != 1 ||
        (one_read && (c.forks.size() != 1 || c.forks[0] != std::vector<std::pair<int, int>>{{0, 0}}
            || c.fork_links[0].to != 2)))
    {
        return nullptr;
    }
    auto g = std::unique_ptr<SnaxGroupDatapaths>(new SnaxGroupDatapaths());
    SnaxDatapathParams p[3];
    p[0].in_types = {I8, I8};
    p[0].op = SNAX_OP_MUL;
    p[1].in_types = {I32};
    p[2].in_types = {I8, I32};
    p[2].rows = c.units[2].cfg.rows;
    for (int k = 0; k < 3; k++)
    {
        p[k].lanes = LANES;
        p[k].op_type = p[k].out_type = I32;
        std::string why;
        g->units.push_back(snax_datapath_new(c.units[k].datapath, p[k], &why));
        if (!g->units.back())
        {
            return nullptr;
        }
    }
    for (int i = 0; i < 2; i++)
    {
        SnaxDatapathParams b;
        b.in_types = {I32};
        b.out_type = I32;
        b.lanes = i == 0 ? LANES : 1;     // a held link's beat is one lane
        b.depth = c.links[i].depth;
        std::string why;
        g->buffers.push_back(snax_datapath_new("LinkBuffer", b, &why));
    }
    if (one_read)
    {
        SnaxDatapathParams b;
        b.in_types = {I8};
        b.out_type = I8;
        b.lanes = LANES;
        b.depth = c.fork_links[0].depth;
        std::string why;
        g->fork_buffers.push_back(snax_datapath_new("LinkBuffer", b, &why));
    }
    g->held.assign(2, SnaxGroupDatapaths::Held());
    g->held[1] = {LANES, I32};
    g->wire(rule);
    return g;
}

// A copy case's datapaths and data (copies lines): each unit a SnaxCopies of its datapath,
// its outer ports by their beat maps, its links copy-major, a buffer per copy; per outer
// input the beats it moves (on its unit's firing, a seed's take or a held row's first firing;
// a sliced one's per pop, through one slicer a channel whose words the tb packs from the
// beats), each output's pushes against the case's results
struct CopyRun
{
    std::unique_ptr<SnaxGroupDatapaths> g;
    std::vector<std::vector<std::vector<uint64_t>>> cur;   // per unit and outer input, its beat
    std::vector<std::vector<size_t>> moved;                 // ... its beats moved
    std::vector<size_t> pushed;                              // per unit, its outer pushes
    struct Chan
    {
        size_t unit = 0;
        int input = 0;
        int col = 0;
        int bits = 0;                   // a slice's
        std::vector<SnaxSlicer> s;      // one a channel
        size_t taken = 0;
    };
    std::vector<Chan> chans;            // per sliced input, the case's din order
    std::map<std::pair<int, int>, SnaxRetyper> retypers;    // per typed port (Case::dtypes)
};

static std::string words_hex(const std::vector<uint64_t> &w)
{
    std::string out;
    char buf[24];
    for (uint64_t x : w)
    {
        snprintf(buf, sizeof(buf), "%s%016llx", out.empty() ? "" : ":", (unsigned long long)x);
        out += buf;
    }
    return out;
}

// Element e of a beat of n elements of t, from the case's numbers
static std::vector<uint64_t> pack_beat(const std::vector<int64_t> &v, size_t at, int n, SnaxType t)
{
    std::vector<uint64_t> w(snax_beat_words(n, t), 0);
    for (int e = 0; e < n; e++)
    {
        snax_lane_set(w.data(), t.width, e, at + e < v.size() ? (uint64_t)v[at + e] : 0);
    }
    return w;
}

// A unit's datapath input j: its outer input (its place among the unit's own), or -1 when a
// link or a fork link feeds it (its outer ones but its seed first, its seed last)
static int outer_of(const UnitLine &u, int j, int n_in)
{
    int plain = u.inputs - (int)u.seed;
    return j < plain ? j : u.seed && j == n_in - 1 ? u.inputs - 1 : -1;
}

static int beat_elements(const std::vector<int> &copies, const std::vector<int> &beat, int lanes)
{
    std::vector<int> pos = snax_beat_positions(copies, std::vector<int>(beat.begin(),
        beat.end() - 1), beat.back(), lanes);
    return *std::max_element(pos.begin(), pos.end()) + 1;
}

static std::unique_ptr<CopyRun> copy_datapaths(const Case &c, const SnaxGroupRule &rule)
{
    if (c.copies.empty() || c.types.size() != c.units.size() || !c.forks.empty() ||
        !c.halos.empty() || c.dout != 1)
    {
        return nullptr;
    }
    auto run = std::unique_ptr<CopyRun>(new CopyRun());
    run->g.reset(new SnaxGroupDatapaths());
    int n = 1;
    for (int x : c.copies)
    {
        n *= x;
    }
    for (size_t k = 0; k < c.units.size(); k++)
    {
        const UnitLine &u = c.units[k];
        const Case::Types &t = c.types[k];
        if (!t.set)
        {
            return nullptr;
        }
        SnaxDatapathParams p;
        p.in_types = t.in;
        p.out_type = t.out;
        p.op_type = t.at;
        p.lanes = t.lanes;
        p.op = t.op;
        p.seed = u.seed;
        p.rows = u.cfg.rows;
        std::vector<SnaxCopyPort> ins;
        run->cur.emplace_back(u.inputs);
        run->moved.emplace_back(u.inputs, 0);
        for (size_t j = 0; j < t.in.size(); j++)
        {
            int o = outer_of(u, j, t.in.size());
            bool seed = u.seed && j + 1 == t.in.size();
            int inner = seed ? snax_seed_lanes(u.datapath, t.lanes) : t.lanes;
            bool held = false;
            for (const SnaxGroupRule::Link &e : c.links)
            {
                held = held || (e.to == (int)k && e.to_input == (int)j && e.hold);
            }
            if (o >= 0)
            {
                auto b = c.beat_in.find({(int)k, o});
                if (b == c.beat_in.end())
                {
                    return nullptr;
                }
                ins.push_back(snax_copy_port(c.copies, t.in[j], inner, b->second));
                run->cur[k][o].assign(snax_beat_words(ins.back().elements(), t.in[j]), 0);
            }
            else
            {
                ins.push_back(snax_copy_port(c.copies, t.in[j], inner, {}, held ? 1 : inner, held));
            }
        }
        auto b = c.beat_out.find(k);
        SnaxCopyPort out = snax_copy_port(c.copies, t.out, snax_seed_lanes(u.datapath, t.lanes),
            b == c.beat_out.end() ? std::vector<int>() : b->second);
        std::vector<std::unique_ptr<SnaxDatapath>> each;
        for (int x = 0; x < n; x++)
        {
            std::string why;
            each.push_back(snax_datapath_new(u.datapath, p, &why));
            if (!each.back())
            {
                printf("%s: unit %s: %s\n", c.name.c_str(), u.name.c_str(), why.c_str());
                return nullptr;
            }
        }
        // NB (D231): a typed port's retyper, type 0's map its beat, the others' its tbeat lines
        for (int o = -1; o < u.inputs; o++)
        {
            auto d = c.dtypes.find({(int)k, o});
            if (d == c.dtypes.end())
            {
                continue;
            }
            if (o < 0 && b == c.beat_out.end())
            {
                return nullptr;
            }
            bool seed = u.seed && o == u.inputs - 1;
            int j = o < 0 ? -1 : seed ? (int)t.in.size() - 1 : o;
            const SnaxCopyPort &port = j < 0 ? out : ins[j];
            std::vector<std::vector<int>> maps = {j < 0 ? b->second : c.beat_in.at({(int)k, o})};
            for (size_t x = 1; x < d->second.size(); x++)
            {
                auto m = c.tbeats.find({(int)k, o});
                if (m == c.tbeats.end() || !m->second.count(x))
                {
                    printf("%s: unit %s port %d: no tbeat for type %ld\n", c.name.c_str(),
                        u.name.c_str(), o, (long)x);
                    return nullptr;
                }
                maps.push_back(m->second.at(x));
            }
            SnaxRetyper r;
            std::string why = d->second[0].width != port.type.width ||
                d->second[0].is_signed != port.type.is_signed ? "its widest type is not its own"
                : r.configure(d->second, maps, c.copies, port.lanes,
                    snax_beat_words(port.elements(), port.type));
            auto task = c.task.find({(int)k, o});
            if (!why.empty() || task == c.task.end() || task->second >= (int)d->second.size())
            {
                printf("%s: unit %s port %d: %s\n", c.name.c_str(), u.name.c_str(), o,
                    why.empty() ? "no task of its types" : why.c_str());
                return nullptr;
            }
            run->retypers[{(int)k, o}] = r;
        }
        run->g->units.emplace_back(new SnaxCopies(std::move(each), ins, out));
    }
    run->g->held.assign(c.links.size(), SnaxGroupDatapaths::Held());
    for (size_t i = 0; i < c.links.size(); i++)
    {
        const SnaxGroupRule::Link &e = c.links[i];
        const Case::Types &t = c.types[e.to];
        SnaxType type = t.in[e.to_input];
        int lanes = e.hold ? 1 : t.lanes;
        run->g->held[i] = {e.hold ? t.lanes : 0, type, true};
        if (!e.depth)
        {
            run->g->buffers.push_back(nullptr);
            continue;
        }
        SnaxDatapathParams b;
        b.in_types = {type};
        b.out_type = type;
        b.lanes = lanes;
        b.depth = e.depth;
        std::vector<std::unique_ptr<SnaxDatapath>> each;
        for (int x = 0; x < n; x++)
        {
            std::string why;
            each.push_back(snax_datapath_new("LinkBuffer", b, &why));
        }
        SnaxCopyPort side = snax_copy_port(c.copies, type, lanes, {});
        run->g->buffers.emplace_back(new SnaxCopies(std::move(each), {side}, side));
    }
    // a sliced input: one slicer a channel, a slice of 64 / d_in bits each
    for (const std::pair<int, int> &x : c.din)
    {
        CopyRun::Chan ch;
        bool found = false;
        for (size_t k = 0; !found && k < c.units.size(); k++)
        {
            for (int i = 0; !found && i < c.units[k].inputs; i++)
            {
                found = c.place[k][i] == x.first;
                ch.unit = k;
                ch.input = i;
            }
        }
        const Case::Types &t = c.types[ch.unit];
        int j = ch.input < c.units[ch.unit].inputs - (int)c.units[ch.unit].seed ? ch.input
            : (int)t.in.size() - 1;
        SnaxType type = t.in[j];
        int per = 64 / (type.width * x.second);
        int elems = beat_elements(c.copies, c.beat_in.at({(int)ch.unit, ch.input}),
            c.units[ch.unit].seed && j + 1 == (int)t.in.size() ? snax_seed_lanes(
            c.units[ch.unit].datapath, t.lanes) : t.lanes);
        ch.col = x.first;
        ch.bits = 64 / x.second;
        ch.s.assign(elems / per, SnaxSlicer());
        for (SnaxSlicer &sl : ch.s)
        {
            sl.d_in = x.second;
        }
        run->chans.push_back(ch);
    }
    run->pushed.assign(c.units.size(), 0);
    run->g->wire(rule);
    return run;
}

// One busy cycle of a copy case's datapaths with the rule's step; "" or what differs
static std::string copy_cycle(const Case &c, CopyRun &r, const SnaxGroupRule::Step &step,
    const CycleLine &l)
{
    std::string why;
    std::vector<std::vector<const uint64_t *>> outer(c.units.size());
    for (size_t k = 0; k < c.units.size(); k++)
    {
        const UnitLine &u = c.units[k];
        const Case::Types &t = c.types[k];
        for (int o = 0; o < u.inputs; o++)
        {
            bool seed = u.seed && o == u.inputs - 1;
            bool hold = std::find(u.hold.begin(), u.hold.end(), o) != u.hold.end();
            bool moves = seed ? step.units[k].seed : hold ? step.units[k].take : step.units[k].fire;
            int j = seed ? (int)t.in.size() - 1 : o;
            SnaxType type = t.in[j];
            int elems = beat_elements(c.copies, c.beat_in.at({(int)k, o}), seed
                ? snax_seed_lanes(u.datapath, t.lanes) : t.lanes);
            const std::vector<int64_t> &feed = c.feeds.count({(int)k, o})
                ? c.feeds.at({(int)k, o}) : std::vector<int64_t>();
            CopyRun::Chan *ch = nullptr;
            for (CopyRun::Chan &x : r.chans)
            {
                ch = x.unit == k && x.input == o ? &x : ch;
            }
            if (ch)
            {
                // NB (D217): every channel's slicer pops, then takes, together
                bool open = ch->s[0].open(moves);
                if (moves)
                {
                    std::vector<uint64_t> beat(r.cur[k][o].size(), 0);
                    for (size_t x = 0; x < ch->s.size(); x++)
                    {
                        snax_lane_set(beat.data(), ch->bits, x, ch->s[x].pop());
                    }
                    std::vector<uint64_t> want = pack_beat(feed, r.moved[k][o] * elems, elems, type);
                    if (beat != want)
                    {
                        why += c.units[k].name + " input " + std::to_string(o) + ": the slicers "
                            "give pop " + std::to_string(r.moved[k][o]) + " apart from its beat; ";
                    }
                    r.cur[k][o] = beat;
                    r.moved[k][o]++;
                }
                if (open && l.valid[ch->col])
                {
                    // word w of channel x: its slice of pops w * d ... w * d + d - 1
                    const int d = ch->s[0].d_in;
                    for (size_t x = 0; x < ch->s.size(); x++)
                    {
                        uint64_t word = 0;
                        for (int i = 0; i < d; i++)
                        {
                            std::vector<uint64_t> b = pack_beat(feed, (ch->taken * d + i) *
                                elems, elems, type);
                            word |= snax_lane_get(b.data(), ch->bits, x) << (i * ch->bits);
                        }
                        ch->s[x].take(word);
                    }
                    ch->taken++;
                }
            }
            else if (moves && r.retypers.count({(int)k, o}))
            {
                // the reader's beat at the task's type, the unit's at its widest
                const SnaxRetyper &rt = r.retypers.at({(int)k, o});
                size_t tt = c.task.at({(int)k, o});
                std::vector<uint64_t> read = pack_beat(feed, r.moved[k][o]++ * rt.words_of(tt) *
                    64 / rt.types[tt].width, rt.words_of(tt) * 64 / rt.types[tt].width,
                    rt.types[tt]);
                read.resize(rt.words, 0);
                rt.widen(read.data(), tt, r.cur[k][o].data());
            }
            else if (moves)
            {
                r.cur[k][o] = pack_beat(feed, r.moved[k][o]++ * elems, elems, type);
            }
            outer[k].push_back(r.cur[k][o].data());
        }
    }
    r.g->cycle(step, outer);
    for (size_t k = 0; k < c.units.size(); k++)
    {
        auto res = c.results.find(k);
        if (!step.units[k].push || res == c.results.end())
        {
            continue;
        }
        const Case::Types &t = c.types[k];
        int elems = beat_elements(c.copies, c.beat_out.at(k), snax_seed_lanes(
            c.units[k].datapath, t.lanes));
        std::vector<uint64_t> want = pack_beat(res->second, r.pushed[k] * elems, elems, t.out);
        std::vector<uint64_t> got = r.g->out(k);
        auto typed = r.retypers.find({(int)k, -1});
        if (typed != r.retypers.end())
        {
            // the writer's beat at the task's type, from the unit's widest
            const SnaxRetyper &rt = typed->second;
            size_t tt = c.task.at({(int)k, -1});
            elems = rt.words_of(tt) * 64 / rt.types[tt].width;
            want = pack_beat(res->second, r.pushed[k] * elems, elems, rt.types[tt]);
            want.resize(rt.words, 0);
            rt.narrow(r.g->out(k).data(), tt, got.data());
        }
        if (got != want || (r.pushed[k] + 1) * elems > res->second.size())
        {
            why += c.units[k].name + ": push " + std::to_string(r.pushed[k]) + " is " +
                words_hex(got) + ", its copies' results " + words_hex(want) +
                "; ";
        }
        r.pushed[k]++;
    }
    return why;
}

// The rule of the case's group; "" or why it refuses the graph
static std::string configure(const Case &c, SnaxGroupRule &rule)
{
    std::vector<SnaxGroupRule::UnitCfg> cfgs;
    for (const UnitLine &u : c.units)
    {
        cfgs.push_back(u.cfg);
    }
    std::vector<std::vector<int>> forks;
    for (const std::vector<std::pair<int, int>> &f : c.forks)
    {
        forks.emplace_back();
        for (const std::pair<int, int> &m : f)
        {
            forks.back().push_back(m.first);
        }
    }
    return rule.configure(cfgs, c.links, c.outputs, forks, c.fork_links, c.halos);
}

static int run(const Case &c)
{
    SnaxGroupRule rule;
    std::vector<uint32_t> ts, rows_of, hold_of, seed_jobs, drain_of;
    for (const UnitLine &u : c.units)
    {
        ts.push_back(u.t);
        rows_of.push_back(u.cfg.rows);
        hold_of.push_back(u.hold_beats);
        seed_jobs.push_back(u.seed_jobs);
        drain_of.push_back(u.drain);
    }
    const std::vector<size_t> held = held_seeds(c), drains = drained(c);
    std::string refused = configure(c, rule);
    if (!refused.empty())
    {
        printf("%s: the group is refused: %s\n", c.name.c_str(), refused.c_str());
        return 1;
    }
    size_t output = rule.output_unit();
    const std::vector<int> &outputs = rule.output_units();
    const uint32_t jobs = c.jobs[0];

    int errors = 0;
    size_t next_expect = 0;
    long run_busy = 0;
    std::unique_ptr<SnaxGroupDatapaths> data = dot_datapaths(c, rule);
    std::unique_ptr<SnaxGroupDatapaths> mac = mac_datapaths(c, rule);
    std::unique_ptr<SnaxGroupDatapaths> forked = fork_datapaths(c, rule);
    std::unique_ptr<SnaxGroupDatapaths> banked = bank_datapaths(c, rule);
    std::unique_ptr<SnaxGroupDatapaths> atax = atax_datapaths(c, rule);
    std::unique_ptr<CopyRun> copied = copy_datapaths(c, rule);
    // atax's: the beats vmul and mac fired, the t pushed, the y rows pushed
    int vmul_fired = 0, mac_fired = 0, t_pushed = 0, y_pushed = 0;
    // the fork's: the rows fired, the sum's seeds taken, the Mac's sums so far and its pushes
    int rows = 0, q_pushed = 0, s_pushed = 0, q_seeded = 0;
    std::vector<int64_t> s_sum(LANES, 0);
    // a bank's (the Mac alone's, or the fork's Mac's): its sums and held r
    const UnitLine &bank_unit = c.units.back();
    BankModel bank(bank_unit.cfg.rows, bank_unit.t, bank_unit.seed);
    int bank_pushed = 0;
    // the seeded Mac's: per lane its job's sum so far, and each job's sums when done
    std::vector<int64_t> job_sum(LANES, 0);
    std::vector<std::vector<int64_t>> job_sums;
    // a held seed's: its register, filled part by part, and the loads made
    std::vector<uint64_t> seed_reg(snax_words(LANES, MAC_OUT), 0);
    std::vector<uint64_t> next_reg(seed_reg.size(), 0);     // ahead: the next load's register
    uint32_t seed_loads = 0;
    int head_fired = 0, pushed = 0;
    // a head that holds b without a bank: the b it took last and the takes so far
    const bool b_held = !c.units.empty() && c.units[0].cfg.hold_beats;
    uint64_t b_kept = 0;
    size_t b_takes = 0;
    // Each job's sum: the head fires n / JOBS beats a job
    uint32_t per_job = jobs && ts.size() > 1 ? ts[0] * ts[1] : 0;
    const int lanes = c.lanes ? c.lanes : LANES;
    SnaxPacker packer;
    packer.d_out = c.dout;
    uint32_t results = 0, packed = 0;   // the run's results and the pushes into the packer
    std::vector<uint64_t> words;
    // Per sliced input: its unit, whether it is the unit's seed, its slicer, the words taken
    // from its reader, the slices popped from the word it holds, put back, and the last slice
    struct Sliced
    {
        size_t unit;
        bool seed;
        bool hold;
        int halo = -1;      // the halo it feeds: it pops on the halo's pop
        SnaxSlicer slicer;
        uint32_t taken = 0;
        uint64_t popped = 0;
        uint64_t slice = 0;
    };
    std::vector<Sliced> sliced;
    for (const std::pair<int, int> &x : c.din)
    {
        Sliced s;
        bool found = false;
        for (size_t k = 0; !found && k < c.units.size(); k++)
        {
            for (int i = 0; !found && i < c.units[k].inputs; i++)
            {
                if (c.place[k][i] == x.first)
                {
                    s.unit = k;
                    s.seed = c.units[k].seed && i == c.units[k].inputs - 1;
                    s.hold = std::find(c.units[k].hold.begin(), c.units[k].hold.end(), i) !=
                        c.units[k].hold.end();
                    for (size_t h = 0; h < c.halos.size(); h++)
                    {
                        s.halo = c.halos[h].to == (int)k && c.halos[h].input == i ? (int)h : s.halo;
                    }
                    found = true;
                }
            }
        }
        s.slicer.d_in = x.second;
        sliced.push_back(s);
    }
    // Word n of a sliced reader: every byte distinct
    auto reader_word = [](uint32_t n) { return 0x0706050403020100ull + n * 0x0808080808080808ull; };
    for (size_t t = 0; t < c.cycles.size(); t++)
    {
        int64_t cycle = t;
        const CycleLine &l = c.cycles[t];
        auto fail = [&](const std::string &why) {
            printf("%s: cycle %ld (line %d): %s\n", c.name.c_str(), (long)cycle, l.lineno,
                why.c_str());
            errors++;
        };
        if (cycle == c.start_cycle)
        {
            SnaxGroupRule::Start answer = rule.start(cycle, c.jobs, ts, rows_of, hold_of,
                seed_jobs, drain_of);
            if (answer == SnaxGroupRule::TAKEN)
            {
                run_busy = 0;
                results = rule.firings_per_run[output] / rule.job_beats[output] *
                    rule.rows[output];
                packed = 0;
                packer.clear();
                for (Sliced &s : sliced)
                {
                    s.slicer.clear();
                    s.taken = 0;
                }
            }
            if (c.start_result != tb_start_names[answer])
            {
                fail(std::string("start ") + tb_start_names[answer] + ", expected " + c.start_result);
            }
        }
        int busy = rule.busy(cycle);
        run_busy += l.busy;
        SnaxGroupRule::Step step;
        step.units.assign(c.units.size(), SnaxGroupRule::UnitStep());
        std::vector<int> took(sliced.size(), 0);
        if (busy)
        {
            // a sliced input's beat is its slicer's word, not its reader's valid
            std::vector<int> seen = l.valid;
            for (size_t j = 0; j < sliced.size(); j++)
            {
                seen[c.din[j].first] = sliced[j].slicer.full;
            }
            std::vector<bool> inputs, seeds, holds, halo_in(c.halos.size(), true);
            for (size_t h = 0; h < c.halos.size(); h++)
            {
                if (c.halos[h].input >= 0)
                {
                    halo_in[h] = seen[c.place[c.halos[h].to][c.halos[h].input]];
                }
            }
            for (size_t k = 0; k < c.units.size(); k++)
            {
                const UnitLine &u = c.units[k];
                bool all = true, kept = true;
                for (int i = 0; i < u.inputs - (int)u.seed; i++)
                {
                    bool source = false;    // a halo's: apart, in halo_in
                    for (const SnaxGroupRule::Halo &h : c.halos)
                    {
                        source = source || (h.to == (int)k && h.input == i);
                    }
                    if (source)
                    {
                        continue;
                    }
                    bool held = std::find(u.hold.begin(), u.hold.end(), i) != u.hold.end();
                    (held ? kept : all) = (held ? kept : all) && seen[c.place[k][i]];
                }
                inputs.push_back(all);
                seeds.push_back(u.seed ? (bool)seen[c.place[k][u.inputs - 1]] : true);
                holds.push_back(kept);
            }
            std::vector<bool> room(c.units.size(), true);
            bool last = packed + 1 == results;
            for (size_t o = 0; o < outputs.size(); o++)
            {
                room[outputs[o]] = l.ready[o];
            }
            room[output] = packer.room(l.ready[0], last);
            step = rule.step(cycle, inputs, seeds, holds, halo_in, room);
            // NB (D180): pop on the unit's firing (a seed's take), then take the reader's word
            // when the slicer was empty or that was its last pop
            for (size_t j = 0; j < sliced.size(); j++)
            {
                Sliced &s = sliced[j];
                bool pop = s.halo >= 0 ? step.halos[s.halo].pop : s.seed ? step.units[s.unit].seed
                    : s.hold ? step.units[s.unit].take : step.units[s.unit].fire;
                bool open = s.slicer.open(pop);
                if (pop)
                {
                    int bits = 64 / s.slicer.d_in, at = s.slicer.count;
                    s.slice = s.slicer.pop();
                    s.popped = (at ? s.popped : 0) | s.slice << (bits * at);
                    if (at == s.slicer.d_in - 1 && s.popped != reader_word(s.taken - 1))
                    {
                        fail("input " + std::to_string(c.din[j].first) + ": its slices give " +
                            std::to_string(s.popped) + ", not the word taken " +
                            std::to_string(reader_word(s.taken - 1)));
                    }
                }
                if (open && l.valid[c.din[j].first])
                {
                    s.slicer.take(reader_word(s.taken++));
                    took[j] = 1;
                }
            }
            int sent = 0;
            if (step.units[output].push)
            {
                uint64_t word;
                sent = packer.push((uint64_t)(-(int64_t)(packed + 1)), last, &word);
                if (sent)
                {
                    words.push_back(word);
                }
                packed++;
            }
            if (c.dout > 1 && sent != l.sent)
            {
                fail("sent " + std::to_string(sent) + ", expected " + std::to_string(l.sent));
            }
            if (data)
            {
                std::vector<uint64_t> a(lanes), bb(lanes);
                // NB (D227): a held b is taken on the rule's take, the kept one used on the
                // other firings, one lane to all
                if (b_held && step.units[0].take)
                {
                    b_kept = b_takes < c.b.size() ? (uint64_t)c.b[b_takes] : 0;
                    b_takes++;
                }
                for (int lane = 0; lane < lanes; lane++)
                {
                    size_t i = (size_t)head_fired * lanes + lane;
                    if (c.lanes)
                    {
                        // past the last beat the head does not fire: any words
                        a[lane] = i < c.a.size() ? (uint64_t)c.a[i] : 0;
                        bb[lane] = b_held ? b_kept : i < c.b.size() ? (uint64_t)c.b[i] : 0;
                    }
                    else
                    {
                        a[lane] = a_of(i);
                        bb[lane] = b_of(i);
                    }
                }
                const std::vector<uint64_t> &out = data->cycle(step, {{a.data(), bb.data()}, {}});
                head_fired += step.units[0].fire;
                if (step.units[output].push)
                {
                    int64_t want = 0;
                    if (c.lanes)
                    {
                        want = (size_t)pushed < c.sums.size() ? c.sums[pushed] : 0;
                    }
                    else
                    {
                        for (uint32_t i = pushed * per_job * LANES; i < (pushed + 1) * per_job * LANES; i++)
                        {
                            want += a_of(i) * b_of(i);
                        }
                    }
                    if ((int64_t)out[0] != want)
                    {
                        fail("result " + std::to_string(pushed) + " is " +
                            std::to_string((int64_t)out[0]) + ", the job's sum " +
                            std::to_string(want));
                    }
                    pushed++;
                }
            }
            if (mac)
            {
                // a and b of firing head_fired, the seed of its job; a broadcast input's beat
                // is its slice (one lane), given to all lanes as SnaxGroup does. A held seed's
                // job takes the register its load's parts filled: load m's seed seed_of(m * 4
                // + l), the job's seed index its load's
                const int parts = c.units[0].cfg.seed_parts;
                uint32_t job = head_fired / ts[0];
                uint32_t seed_at = parts ? job / c.units[0].seed_jobs : job;
                std::vector<uint64_t> ab[2] = {{0}, {0}}, wide[2] = {{0}, {0}};
                std::vector<uint64_t> seed(snax_words(LANES, MAC_OUT), 0);
                for (int lane = 0; lane < LANES; lane++)
                {
                    int i = head_fired * LANES + lane;
                    snax_lane_set(ab[0].data(), MAC_IN.width, lane, a_of(i));
                    snax_lane_set(ab[1].data(), MAC_IN.width, lane, b_of(i));
                    snax_lane_set(seed.data(), MAC_OUT.width, lane, seed_of(
                        (parts ? seed_loads : job) * LANES + lane));
                }
                const bool ahead = c.units[0].cfg.seed_ahead;
                if (ahead && step.units[0].swap)
                {
                    seed_reg = next_reg;    // the swap reads the parts before this cycle's pop
                }
                if (parts && step.units[0].pop)
                {
                    // the part's words of the load's seed beat into the register (ahead: the
                    // next load's)
                    size_t w = seed_reg.size() / parts, p = step.units[0].part;
                    std::copy(seed.begin() + p * w, seed.begin() + (p + 1) * w,
                        (ahead ? next_reg : seed_reg).begin() + p * w);
                    seed_loads += p + 1 == (size_t)parts;
                }
                std::vector<const uint64_t *> outer = {ab[0].data(), ab[1].data(),
                    parts ? seed_reg.data() : seed.data()};
                const uint64_t *one[2] = {nullptr, nullptr};     // a broadcast's slice
                for (size_t j = 0; j < sliced.size(); j++)
                {
                    int x = c.din[j].first;
                    snax_broadcast(&sliced[j].slice, LANES, MAC_IN, wide[x].data());
                    outer[x] = wide[x].data();
                    one[x] = &sliced[j].slice;
                }
                const std::vector<uint64_t> &out = mac->cycle(step, {outer});
                if (step.units[0].push)
                {
                    for (int lane = 0; lane < LANES; lane++)
                    {
                        int64_t got = (int64_t)snax_lane_cast(snax_lane_get(out.data(),
                            MAC_OUT.width, lane), MAC_OUT, {64, true});
                        int64_t sum = (size_t)pushed < job_sums.size() ? job_sums[pushed][lane]
                            : 0;
                        if (got != sum)
                        {
                            fail("result " + std::to_string(pushed) + " lane " +
                                std::to_string(lane) + " is " + std::to_string(got) +
                                ", its job's seed + products " + std::to_string(sum));
                        }
                    }
                    pushed++;
                }
                // the sum the tb works out itself: from the seed on a job's first firing
                if (step.units[0].fire)
                {
                    for (int lane = 0; lane < LANES; lane++)
                    {
                        int i = head_fired * LANES + lane;
                        int64_t v[2] = {a_of(i), b_of(i)};
                        for (int x = 0; x < 2; x++)
                        {
                            v[x] = one[x] ? (int8_t)(*one[x] & 0xff) : v[x];
                        }
                        job_sum[lane] = (head_fired % ts[0] ? job_sum[lane]
                            : seed_of(seed_at * LANES + lane)) + v[0] * v[1];
                    }
                    if (head_fired % ts[0] == ts[0] - 1)
                    {
                        job_sums.push_back(job_sum);
                    }
                    head_fired++;
                }
            }
        }
        if (busy && copied)
        {
            std::string why = copy_cycle(c, *copied, step, l);
            if (!why.empty())
            {
                fail(why);
            }
        }
        if (busy && banked)
        {
            // row f / ROWS of A on a (a_of), r held a row on every lane of b
            std::vector<uint64_t> A(1, 0), R(1, 0);
            std::vector<int64_t> a(LANES);
            int64_t r = bank.held(step.units[0].take);
            for (int lane = 0; lane < LANES; lane++)
            {
                a[lane] = a_of(bank.fired * LANES + lane);
                snax_lane_set(A.data(), I8.width, lane, a[lane]);
                snax_lane_set(R.data(), I8.width, lane, r);
            }
            std::vector<uint64_t> seed = bank.seed_beat();
            std::vector<const uint64_t *> outer = {A.data(), R.data()};
            if (bank.seeded)
            {
                outer.push_back(seed.data());
            }
            banked->cycle(step, {outer});
            std::string why;
            if (step.units[0].push && !bank_result(bank, banked->out(0), &why))
            {
                fail(why);
            }
            bank_pushed += step.units[0].push;
            if (step.units[0].fire)
            {
                bank.fire(step.units[0].take, a);
            }
        }
        if (busy && forked)
        {
            // row i of A on vmul.a and mac.a, p on vmul.b, r_i on every lane of mac.b
            std::vector<uint64_t> A(1, 0), P(1, 0), R(1, 0);
            std::vector<uint64_t> q_seed(1, 0), s_seed(snax_words(LANES, I32), 0);
            for (int lane = 0; lane < LANES; lane++)
            {
                snax_lane_set(A.data(), I8.width, lane, a_of(rows * LANES + lane));
                snax_lane_set(P.data(), I8.width, lane, p_of(lane));
                snax_lane_set(R.data(), I8.width, lane, bank.rows > 1
                    ? bank.held(step.units[2].take) : r_of(rows));
                snax_lane_set(s_seed.data(), I32.width, lane, seed_of(lane));
            }
            snax_lane_set(q_seed.data(), I32.width, 0, seed_of(100 + q_seeded));
            std::vector<std::vector<const uint64_t *>> outer = {{A.data(), P.data()}, {},
                {A.data(), R.data()}};
            if (c.units[1].seed)
            {
                outer[1].push_back(q_seed.data());
            }
            std::vector<uint64_t> bank_seed = bank.seed_beat();
            if (c.units[2].seed)
            {
                outer[2].push_back(bank.rows > 1 ? bank_seed.data() : s_seed.data());
            }
            forked->cycle(step, outer);
            if (step.units[0].fire != step.units[2].fire)
            {
                fail("vmul and mac fire apart on their forked input");
            }
            q_seeded += step.units[1].seed;
            if (step.units[1].push)
            {
                // q's partial over its T rows of A
                int64_t want = c.units[1].seed ? seed_of(100 + q_pushed) : 0;
                for (uint32_t f = q_pushed * ts[1]; f < (q_pushed + 1) * ts[1]; f++)
                {
                    for (int lane = 0; lane < LANES; lane++)
                    {
                        want += a_of(f * LANES + lane) * p_of(lane);
                    }
                }
                int64_t got = (int64_t)snax_lane_cast(snax_lane_get(forked->out(1).data(),
                    I32.width, 0), I32, {64, true});
                if (got != want)
                {
                    fail("q[" + std::to_string(q_pushed) + "] is " + std::to_string(got) +
                        ", (A p)[" + std::to_string(q_pushed) + "] " + std::to_string(want));
                }
                q_pushed++;
            }
            std::string why;
            if (step.units[2].push && bank.rows > 1 && !bank_result(bank, forked->out(2), &why))
            {
                fail("s: " + why);
            }
            if (step.units[2].push && bank.rows > 1)
            {
                s_pushed++;
            }
            if (step.units[2].fire && bank.rows > 1)
            {
                std::vector<int64_t> a(LANES);
                for (int lane = 0; lane < LANES; lane++)
                {
                    a[lane] = a_of(rows * LANES + lane);
                }
                bank.fire(step.units[2].take, a);
            }
            if (step.units[2].push && bank.rows == 1)
            {
                for (int lane = 0; lane < LANES; lane++)
                {
                    int64_t got = (int64_t)snax_lane_cast(snax_lane_get(forked->out(2).data(),
                        I32.width, lane), I32, {64, true});
                    if (got != s_sum[lane])
                    {
                        fail("s[" + std::to_string(lane) + "] is " + std::to_string(got) +
                            ", (A^T r)[" + std::to_string(lane) + "] " +
                            std::to_string(s_sum[lane]));
                    }
                }
                s_pushed++;
            }
            if (step.units[2].fire && bank.rows == 1)
            {
                for (int lane = 0; lane < LANES; lane++)
                {
                    s_sum[lane] = (rows % ts[2] ? s_sum[lane] : c.units[2].seed ? seed_of(lane)
                        : 0) + a_of(rows * LANES + lane) * r_of(rows);
                }
            }
            rows += step.units[0].fire;
        }
        if (busy && atax)
        {
            // beat f of A: row f / ROWS of A, its slice f mod ROWS; x the same slice of x
            const int rows_a = c.units[2].cfg.rows;
            auto A = [](int f, int lane) { return a_of(f * LANES + lane); };
            auto x = [rows_a](int f, int lane) { return p_of((f % rows_a) * LANES + lane); };
            std::vector<uint64_t> va(1, 0), vx(1, 0), ma(1, 0);
            for (int lane = 0; lane < LANES; lane++)
            {
                snax_lane_set(va.data(), I8.width, lane, A(vmul_fired, lane));
                snax_lane_set(vx.data(), I8.width, lane, x(vmul_fired, lane));
                snax_lane_set(ma.data(), I8.width, lane, A(mac_fired, lane));
            }
            std::vector<std::vector<const uint64_t *>> outer = {{va.data(), vx.data()}, {}, {}};
            if (c.fork_links.empty())
            {
                outer[2].push_back(ma.data());
            }
            atax->cycle(step, outer);
            // t[i] = A[i] x, y[r][l] = sum over i of A[i][r * LANES + l] t[i]
            auto t_of = [&](int i) {
                int64_t t = 0;
                for (int f = i * rows_a; f < (i + 1) * rows_a; f++)
                {
                    for (int lane = 0; lane < LANES; lane++)
                    {
                        t += A(f, lane) * x(f, lane);
                    }
                }
                return t;
            };
            if (step.units[1].push)
            {
                int64_t got = (int64_t)snax_lane_cast(snax_lane_get(atax->out(1).data(),
                    I32.width, 0), I32, {64, true});
                if (got != t_of(t_pushed))
                {
                    fail("t[" + std::to_string(t_pushed) + "] is " + std::to_string(got) +
                        ", (A x)[" + std::to_string(t_pushed) + "] " +
                        std::to_string(t_of(t_pushed)));
                }
                t_pushed++;
            }
            if (step.units[2].push)
            {
                int r = y_pushed % rows_a, m = (int)(ts[2] / rows_a);
                for (int lane = 0; lane < LANES; lane++)
                {
                    int64_t want = 0;
                    for (int i = 0; i < m; i++)
                    {
                        want += A(i * rows_a + r, lane) * t_of(i);
                    }
                    int64_t got = (int64_t)snax_lane_cast(snax_lane_get(atax->out(2).data(),
                        I32.width, lane), I32, {64, true});
                    if (got != want)
                    {
                        fail("y[" + std::to_string(r * LANES + lane) + "] is " +
                            std::to_string(got) + ", (A^T t)[" + std::to_string(r * LANES +
                            lane) + "] " + std::to_string(want));
                    }
                }
                y_pushed++;
            }
            vmul_fired += step.units[0].fire;
            mac_fired += step.units[2].fire;
        }
        if (!c.din.empty() && took != l.took)
        {
            std::string got, want;
            for (size_t j = 0; j < took.size(); j++)
            {
                got += (j ? " " : "") + std::to_string(took[j]);
                want += (j ? " " : "") + std::to_string(l.took[j]);
            }
            fail("took " + got + ", expected " + want);
        }
        for (size_t h = 0; h < held.size(); h++)
        {
            const SnaxGroupRule::UnitStep &st = step.units[held[h]];
            if (st.pop != (bool)l.pops[h])
            {
                fail(c.units[held[h]].name + ": pop " + std::to_string(st.pop) + ", expected " +
                    std::to_string(l.pops[h]));
            }
        }
        for (size_t h = 0; h < drains.size(); h++)
        {
            const SnaxGroupRule::UnitStep &st = step.units[drains[h]];
            if (st.drain != (bool)l.drains[h])
            {
                fail(c.units[drains[h]].name + ": drain " + std::to_string(st.drain) +
                    ", expected " + std::to_string(l.drains[h]));
            }
        }
        if (busy != l.busy)
        {
            fail("busy " + std::to_string(busy) + ", expected " + std::to_string(l.busy));
        }
        for (size_t k = 0; k < c.units.size(); k++)
        {
            if (step.units[k].fire != (bool)l.fire[k] || step.units[k].push != (bool)l.give[k])
            {
                fail(c.units[k].name + ": fire " + std::to_string(step.units[k].fire) + " give " +
                    std::to_string(step.units[k].push) + ", expected " +
                    std::to_string(l.fire[k]) + " " + std::to_string(l.give[k]));
            }
        }
        size_t b = 0;
        for (size_t k = 0; busy && k < c.links.size(); k++)
        {
            if (c.links[k].depth == 0)
            {
                continue;
            }
            if (step.links[k].occupancy != l.occupancy[b])
            {
                fail("buffer " + std::to_string(k) + ": occupancy " +
                    std::to_string(step.links[k].occupancy) + ", expected " +
                    std::to_string(l.occupancy[b]));
            }
            b++;
        }
        for (size_t h = 0; busy && h < c.halos.size(); h++)
        {
            if (step.halos[h].load != (bool)l.loads[h])
            {
                fail("halo " + std::to_string(h) + ": load " + std::to_string(step.halos[h].load) +
                    ", expected " + std::to_string(l.loads[h]));
            }
        }
        for (size_t k = 0; busy && k < c.fork_links.size(); k++, b++)
        {
            if (step.fork_links[k].occupancy != l.occupancy[b])
            {
                fail("fork link " + std::to_string(k) + ": occupancy " +
                    std::to_string(step.fork_links[k].occupancy) + ", expected " +
                    std::to_string(l.occupancy[b]));
            }
        }
        if (busy && step.end)
        {
            std::string got = rule.run_line();
            long bs, si, so, fl;
            if (sscanf(got.c_str(), "run index=%*d firings=%*u busy=%ld stall_in=%ld "
                    "stall_out=%ld flush=%ld", &bs, &si, &so, &fl) != 4 ||
                bs + si + so + fl != run_busy)
            {
                fail("\"" + got + "\" does not add up to the run's " + std::to_string(run_busy) +
                    " busy cycles");
            }
            if (next_expect >= c.expects.size() || got != c.expects[next_expect])
            {
                fail("\"" + got + "\", expected \"" + (next_expect < c.expects.size()
                    ? c.expects[next_expect] : std::string("none")) + "\"");
            }
            next_expect++;
        }
    }
    if (mac && pushed != (int)jobs)
    {
        printf("%s: %d result(s) pushed, %u jobs\n", c.name.c_str(), pushed, jobs);
        errors++;
    }
    if (banked && bank_pushed != (int)(jobs * bank.rows))
    {
        printf("%s: %d result(s) pushed, %u jobs of %d rows\n", c.name.c_str(), bank_pushed,
            jobs, bank.rows);
        errors++;
    }
    if (forked && (q_pushed != (int)c.jobs[0] || s_pushed != (int)c.jobs[1] * bank.rows))
    {
        printf("%s: %d q and %d s result(s) pushed, jobs %u and %u\n", c.name.c_str(), q_pushed,
            s_pushed, c.jobs[0], c.jobs[1]);
        errors++;
    }
    if (atax && (t_pushed != (int)(ts[2] / c.units[2].cfg.rows) * (int)jobs ||
        y_pushed != c.units[2].cfg.rows * (int)jobs))
    {
        printf("%s: %d t and %d y result(s) pushed\n", c.name.c_str(), t_pushed, y_pushed);
        errors++;
    }
    if (data && c.lanes && (size_t)pushed != c.sums.size())
    {
        printf("%s: %d result(s) pushed, %zu sums in the case\n", c.name.c_str(), pushed,
            c.sums.size());
        errors++;
    }
    for (size_t k = 0; copied && k < c.units.size(); k++)
    {
        auto res = c.results.find(k);
        int elems = res == c.results.end() ? 1 : beat_elements(c.copies, c.beat_out.at(k),
            snax_seed_lanes(c.units[k].datapath, c.types[k].lanes));
        if (res != c.results.end() && copied->pushed[k] * elems != res->second.size())
        {
            printf("%s: %s pushed %zu beats, the case's results %zu\n", c.name.c_str(),
                c.units[k].name.c_str(), copied->pushed[k], res->second.size() / elems);
            errors++;
        }
    }
    if (!c.copies.empty() && !copied)
    {
        printf("%s: its copies lines do not give a copy check\n", c.name.c_str());
        errors++;
    }
    if (next_expect < c.expects.size())
    {
        printf("%s: %zu run line(s) expected, %zu given\n", c.name.c_str(), c.expects.size(),
            next_expect);
        errors++;
    }
    if (c.dout > 1 && words != c.words)
    {
        printf("%s: %zu word(s) sent, the case's %zu differ\n", c.name.c_str(), words.size(),
            c.words.size());
        for (size_t i = 0; i < words.size(); i++)
        {
            printf("  word %zu: 0x%016llx\n", i, (unsigned long long)words[i]);
        }
        errors++;
    }
    return errors;
}

int main(int argc, char **argv)
{
    return tb_main<Case>(argc, argv, parse, run, [](const Case &c) {
        SnaxGroupRule rule;
        bool data = configure(c, rule).empty() && (dot_datapaths(c, rule) ||
            mac_datapaths(c, rule) || fork_datapaths(c, rule) || bank_datapaths(c, rule) ||
            atax_datapaths(c, rule) || copy_datapaths(c, rule));
        printf("%s: %zu units, %zu cycles, %zu run(s)%s\n", c.name.c_str(), c.units.size(),
            c.cycles.size(), c.expects.size(), data ? ", data" : "");
    });
}
