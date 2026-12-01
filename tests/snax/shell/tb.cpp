// Copyright 2026 KU Leuven.
// Licensed under the Apache License, Version 2.0, see LICENSE for details.
// SPDX-License-Identifier: Apache-2.0

// SnaxShell's rule against hand-worked cases (README.md): each case file
// gives the group's read-write CSRs and the unit behind it, then, per cycle,
// each input's valid, the output's ready, at most one CSR access with its
// expected result, and the expected STATUS. The tb steps snax_shell.hpp's rule
// with snax_group.hpp's (a group of one unit), wired as GVSoC wires them: the shell's accepted start
// (but the empty run) starts the unit with JOBS and JOB_BEATS, and the unit's
// busy feeds the shell. A case with a halo line is the row blur's group:
// a SimdLanes axpbypcz unit of W uint8 lanes whose one outer input
// feeds a HaloLink of T taps, through a slicer with din; the tb runs the
// rule's halo and the datapaths (snax_group.hpp's SnaxGroupDatapaths) on the
// case's data and checks each pushed beat against its outs.
//
//   tb CASE...
//
// Exit 1 on any difference.

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "snax_shell.hpp"
#include "snax_datapath.hpp"
#include "snax_group.hpp"
#include "../tb_common.hpp"


struct CycleLine
{
    std::vector<int> valid;     // per input
    int ready;
    char access;                // 'w', 'r', '-' (none) or '.' (the write above still held)
    int offset;
    uint32_t value;             // a write's value
    int64_t result;             // a write's answer cycle, a read's value; -1 for '-' and '.'
    int status;
    int lineno;
};

struct Case
{
    std::string name;
    std::vector<std::string> csrs = {"START", "JOBS"};    // the read-write CSRs
    std::vector<int> csr_widths = {0, 0};   // a scalar's own width (NAME:W), 0: job_width
    std::vector<std::vector<uint32_t>> words;   // each started run's expected words, in order
    int latency = 0;
    int ii = 1;
    int inputs = 2;
    int job_width = 32;         // JOBS and JOB_BEATS (START is 1)
    int busy_counter_width = 32;     // BUSY_COUNTER
    int halo_taps = 0;          // with a halo: the row blur's taps T and lanes W
    int halo_lanes = 0;
    int din = 1;                // the halo's source through a slicer of din pops a word
    std::vector<int64_t> data;  // the source's elements in stream order
    std::vector<int64_t> outs;  // each pushed beat's W elements in order
    std::vector<CycleLine> cycles;
};

static bool number(const std::string &token, int64_t &value)
{
    char *end;
    value = std::strtoll(token.c_str(), &end, 0);
    return !token.empty() && *end == '\0';
}

// A cycle line: VALID... READY ACCESS RESULT STATUS, ACCESS being `w OFFSET
// VALUE`, `r OFFSET`, `-` or `.`
static bool parse_cycle(const std::string &line, int inputs, CycleLine &l)
{
    std::istringstream cs(line);
    std::vector<std::string> t;
    std::string token;
    while (cs >> token)
    {
        t.push_back(token);
    }
    size_t at = inputs + 1;
    if (t.size() < at + 3)
    {
        return false;
    }
    int64_t v;
    l.valid.resize(inputs);
    for (int i = 0; i < inputs; i++)
    {
        if (!number(t[i], v)) return false;
        l.valid[i] = v;
    }
    if (!number(t[inputs], v)) return false;
    l.ready = v;
    l.access = t[at].size() == 1 ? t[at][0] : '?';
    l.offset = -1;
    l.value = 0;
    size_t rest = at + 1;
    if (l.access == 'w')
    {
        if (t.size() != at + 5 || !number(t[at + 1], v)) return false;
        l.offset = v;
        if (!number(t[at + 2], v)) return false;
        l.value = v;
        rest = at + 3;
    }
    else if (l.access == 'r')
    {
        if (t.size() != at + 4 || !number(t[at + 1], v)) return false;
        l.offset = v;
        rest = at + 2;
    }
    else if (l.access != '-' && l.access != '.')
    {
        return false;
    }
    else if (t.size() != at + 3)
    {
        return false;
    }
    if (l.access == '-' || l.access == '.')
    {
        if (t[rest] != "-") return false;
        l.result = -1;
    }
    else if (!number(t[rest], l.result))
    {
        return false;
    }
    if (!number(t[rest + 1], v)) return false;
    l.status = v;
    return true;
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
            CycleLine l;
            ok = parse_cycle(line, c.inputs, l);
            l.lineno = lineno;
            c.cycles.push_back(l);
        }
        else if (key == "csrs")
        {
            // START, JOBS, then the units' (JOB_BEATS, a scalar's NAME[:W])
            c.csrs.clear();
            c.csr_widths.clear();
            std::string word;
            while (ss >> word)
            {
                size_t colon = word.find(':');
                int w = colon == std::string::npos ? 0 : std::atoi(word.c_str() + colon + 1);
                c.csrs.push_back(word.substr(0, colon));
                c.csr_widths.push_back(w);
                ok = ok && (colon == std::string::npos || (w >= 1 && w <= 32));
            }
            ok = ok && c.csrs.size() >= 2 && c.csrs[0] == "START" && c.csrs[1] == "JOBS";
        }
        else if (key == "words")
        {
            // a started run's words, as the shell sends them: JOBS, JOB_BEATS (or 1), scalars
            std::vector<uint32_t> w;
            std::string token;
            int64_t v;
            while (ss >> token)
            {
                ok = ok && number(token, v);
                w.push_back((uint32_t)v);
            }
            ok = ok && w.size() >= 2;
            c.words.push_back(w);
        }
        else if (key == "latency") { ok = (bool)(ss >> c.latency); }
        else if (key == "ii") { ok = (bool)(ss >> c.ii); }
        else if (key == "inputs") { ok = (bool)(ss >> c.inputs) && c.inputs > 0; }
        else if (key == "job_width")
        {
            ok = (bool)(ss >> c.job_width) && c.job_width >= 1 && c.job_width <= 32;
        }
        else if (key == "busy_counter_width")
        {
            ok = (bool)(ss >> c.busy_counter_width) && c.busy_counter_width >= 1 && c.busy_counter_width <= 32;
        }
        else if (key == "halo")
        {
            ok = (bool)(ss >> c.halo_taps >> c.halo_lanes) && c.halo_taps >= 2 &&
                (c.halo_lanes == 1 || c.halo_lanes == 2 || c.halo_lanes == 4 ||
                 c.halo_lanes % 8 == 0);
        }
        else if (key == "din")
        {
            ok = (bool)(ss >> c.din) && (c.din == 2 || c.din == 4 || c.din == 8);
        }
        else if (key == "data" || key == "outs")
        {
            std::string token;
            int64_t v;
            while (ss >> token)
            {
                ok = ok && number(token, v) && v >= 0 && v <= 255;
                (key == "data" ? c.data : c.outs).push_back(v);
            }
        }
        else if (key == "cycles") { in_cycles = true; }
        else { ok = false; }
        if (!ok)
        {
            fprintf(stderr, "%s:%d: cannot read \"%s\"\n", path.c_str(), lineno, raw.c_str());
            return false;
        }
    }
    return true;
}

// Runs one case; returns the number of differences
static int run(const Case &c)
{
    SnaxGroupRule unit;
    SnaxGroupRule::UnitCfg cfg;
    cfg.latency = c.latency;
    cfg.ii = c.ii;
    const SnaxType u8 = {8, false}, u16 = {16, false};
    const int w = c.halo_lanes;
    SnaxGroupDatapaths data;
    if (c.halo_taps)
    {
        // the row blur (snax-forge's blur_rows_v1): (a + 2 b + c) >> 2 at uint16 into uint8
        SnaxGroupRule::Halo h;
        h.to = 0;
        h.input = 0;
        h.held = (c.halo_taps - 1 + w - 1) / w;
        for (int t = 0; t < c.halo_taps; t++)
        {
            h.taps.push_back(t);
        }
        std::string why = unit.configure({cfg}, {}, {}, {}, {}, {h});
        SnaxDatapathParams p;
        p.in_types.assign(c.halo_taps, u8);
        p.op_type = u16;
        p.out_type = u8;
        p.lanes = w;
        p.op = SNAX_OP_AXPBYPCZ;
        p.has_k2 = true;
        p.k2 = 2;
        p.has_d = true;
        p.d = 4;
        data.units.push_back(snax_datapath_new("SimdLanes", p, &why));
        SnaxDatapathParams hp;
        hp.taps = c.halo_taps;
        hp.lanes = w;
        hp.in_types = {u8};
        hp.op_type = hp.out_type = u8;
        data.halo_links.push_back(snax_datapath_new("HaloLink", hp, &why));
        if (!data.units[0] || !data.halo_links[0])
        {
            printf("%s: %s\n", c.name.c_str(), why.c_str());
            return 1;
        }
        data.buffers.resize(0);
        data.wire(unit);
    }
    else
    {
        unit.configure({cfg}, {});
    }
    SnaxSlicer slicer;
    slicer.d_in = c.din;
    size_t popped = 0, taken = 0, pushed = 0;    // source beats popped, words taken, beats out
    SnaxShellRule shell;
    std::vector<int> job_beats, scalars;
    for (size_t i = 2; i < c.csrs.size(); i++)
    {
        (c.csrs[i] == "JOB_BEATS" ? job_beats : scalars).push_back(i);
    }
    std::vector<int> widths = {1};
    for (size_t i = 1; i < c.csrs.size(); i++)
    {
        widths.push_back(c.csr_widths[i] ? c.csr_widths[i] : c.job_width);
    }
    shell.configure(c.csrs.size(), job_beats, widths, c.busy_counter_width, scalars);
    size_t started = 0;
    int nb_rw = c.csrs.size();

    int errors = 0;
    auto fail = [&](int64_t cycle, const CycleLine &l, const std::string &why) {
        printf("%s: cycle %ld (line %d): %s\n", c.name.c_str(), (long)cycle, l.lineno, why.c_str());
        errors++;
    };

    // The shell's accepted start in cycle (not the empty run): JOBS and
    // JOB_BEATS to the unit's ctrl
    auto start_unit = [&](int64_t cycle, const CycleLine &l) {
        std::vector<uint32_t> w = shell.words();
        if (started < c.words.size() && w != c.words[started])
        {
            std::string got;
            for (uint32_t x : w)
            {
                got += " " + std::to_string(x);
            }
            fail(cycle, l, "the start sends" + got + ", not the case's words line " +
                std::to_string(started));
        }
        started++;
        SnaxGroupRule::Start answer = unit.start(cycle, w[0], {w[1]});
        if (answer == SnaxGroupRule::REFUSED)
        {
            fail(cycle, l, "the unit refused a start the shell sent while idle");
        }
        else if (answer == SnaxGroupRule::TAKEN)
        {
            shell.busy(cycle, true);
        }
    };

    // The write in flight: its line, and the cycle it was answered (-1 while held)
    const CycleLine *pending = nullptr;
    int64_t pending_cycle = 0, answered = -1;
    for (size_t t = 0; t < c.cycles.size(); t++)
    {
        int64_t cycle = t;
        const CycleLine &l = c.cycles[t];

        // A held write taken in E + 1 and answered; a held start goes to the unit
        if (shell.held && shell.release_cycle() == cycle)
        {
            SnaxShellRule::Write w = shell.release(cycle);
            if (w.start && !w.empty)
            {
                start_unit(cycle, l);
            }
            answered = cycle;
            slicer.clear();
        }

        if (pending != nullptr && answered != -1 && answered < cycle)
        {
            // The write ended before this line: check its answer cycle
            if (answered != pending->result)
            {
                fail(pending_cycle, *pending, "write answered in cycle " + std::to_string(answered) +
                    ", expected " + std::to_string(pending->result));
            }
            pending = nullptr;
        }
        if (l.access == '.')
        {
            if (pending == nullptr)
            {
                fail(cycle, l, "`.` with no held write: it was answered by then");
            }
        }
        else if (pending != nullptr)
        {
            fail(cycle, l, "a new access while the write of cycle " + std::to_string(pending_cycle) +
                " is still held");
            pending = nullptr;
        }

        if (l.access == 'w')
        {
            if (l.offset < 0 || l.offset >= nb_rw)
            {
                fail(cycle, l, "a write to a read-only or unknown CSR");
            }
            else
            {
                SnaxShellRule::Write w = shell.write(cycle, l.offset, l.value);
                pending = &l;
                pending_cycle = cycle;
                answered = w.held ? -1 : cycle;
                if (w.start && !w.empty)
                {
                    start_unit(cycle, l);
                    slicer.clear();
                }
            }
        }
        else if (l.access == 'r')
        {
            if (l.offset < 0 || l.offset >= nb_rw + 2)
            {
                fail(cycle, l, "a read of an unknown CSR");
            }
            else
            {
                uint32_t got = shell.read(cycle, l.offset);
                if ((int64_t)got != l.result)
                {
                    fail(cycle, l, "read " + std::to_string(l.offset) + " gives " +
                        std::to_string(got) + ", expected " + std::to_string(l.result));
                }
            }
        }

        // The unit's busy cycle; its last one clears the busy wire
        if (unit.busy(cycle))
        {
            bool inputs = true;
            for (int v : l.valid)
            {
                inputs = inputs && v;
            }
            SnaxGroupRule::Step step;
            if (c.halo_taps)
            {
                // NB (D211): the source's valid apart; a sliced one's is the slicer's word
                bool there = c.din > 1 ? slicer.full : (bool)l.valid[0];
                step = unit.step(cycle, {true}, {true}, {true}, {there}, {l.ready != 0});
                std::vector<uint64_t> beat(snax_words(w, u8), 0);
                const uint64_t mask = c.din > 1 ? ((uint64_t)1 << (64 / c.din)) - 1 : 0;
                if (c.din > 1)
                {
                    beat[0] = slicer.word >> (slicer.count * (64 / c.din)) & mask;
                }
                else
                {
                    for (int lane = 0; lane < w; lane++)
                    {
                        size_t e = popped * w + lane;
                        snax_lane_set(beat.data(), 8, lane, e < c.data.size() ? c.data[e] : 0);
                    }
                }
                const std::vector<uint64_t> &out = data.cycle(step, {{beat.data()}});
                bool pop = step.halos[0].pop;
                if (c.din > 1)
                {
                    bool open = slicer.open(pop);
                    if (pop)
                    {
                        slicer.pop();
                    }
                    if (open && l.valid[0])
                    {
                        uint64_t word = 0;
                        for (int b = 0; b < 8; b++)
                        {
                            size_t e = taken * 8 + b;
                            word |= (uint64_t)(e < c.data.size() ? c.data[e] : 0) << (8 * b);
                        }
                        slicer.take(word);
                        taken++;
                    }
                }
                popped += pop;
                if (step.units[0].push)
                {
                    for (int lane = 0; lane < w; lane++)
                    {
                        size_t e = pushed * w + lane;
                        int64_t got = snax_lane_get(out.data(), 8, lane);
                        if (e >= c.outs.size() || got != c.outs[e])
                        {
                            fail(cycle, l, "out element " + std::to_string(e) + " is " +
                                std::to_string(got) + ", expected " + (e < c.outs.size() ?
                                std::to_string(c.outs[e]) : std::string("none")));
                        }
                    }
                    pushed++;
                }
            }
            else
            {
                step = unit.step(cycle, {inputs}, {l.ready != 0});
            }
            if (step.end)
            {
                shell.busy(cycle, false);
            }
        }

        int status = shell.read(cycle, nb_rw);
        if (status != l.status)
        {
            fail(cycle, l, "STATUS " + std::to_string(status) + ", expected " +
                std::to_string(l.status));
        }
    }
    if (c.halo_taps && pushed * w != c.outs.size())
    {
        printf("%s: %zu elements pushed, %zu outs\n", c.name.c_str(), pushed * w, c.outs.size());
        errors++;
    }
    if (!c.words.empty() && started != c.words.size())
    {
        printf("%s: %zu runs started, %zu words lines\n", c.name.c_str(), started, c.words.size());
        errors++;
    }
    if (pending != nullptr)
    {
        if (answered == -1)
        {
            printf("%s: the write of cycle %ld is still held after the last cycle\n",
                c.name.c_str(), (long)pending_cycle);
            errors++;
        }
        else if (answered != pending->result)
        {
            printf("%s: cycle %ld: write answered in cycle %ld, expected %ld\n", c.name.c_str(),
                (long)pending_cycle, (long)answered, (long)pending->result);
            errors++;
        }
    }
    return errors;
}

int main(int argc, char **argv)
{
    return tb_main<Case>(argc, argv, parse, run, [](const Case &c) {
        printf("%s: %zu cycles\n", c.name.c_str(), c.cycles.size());
    });
}
