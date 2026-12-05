// Copyright 2026 KU Leuven.
// Licensed under the Apache License, Version 2.0, see LICENSE for details.
// SPDX-License-Identifier: Apache-2.0

// The datapath classes of snax/snax_datapath.hpp against NumPy's vectors
// (README.md, vectors.txt written by gen.py): per test a datapath built from
// the registry by its catalogue name and params, then per step the enables
// and the inputs; eval's output must be the step's expected lanes, then
// commit clocks it. Also checks the registry: every catalogue name builds,
// an unknown one, a Mac of the wrong shape and a seed where none is taken are
// refused, and a seed has its output's lanes (snax_seed_lanes).
//
//   tb VECTORS
//
// Exit 1 on any difference.

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "snax_datapath.hpp"
#include "../tb_common.hpp"


struct Step
{
    std::vector<std::pair<std::string, uint64_t>> sets;    // slots set from their CSRs first
    SnaxEnables en;
    std::vector<std::vector<int64_t>> in;   // per input, its lanes
    std::vector<int64_t> out;
};

struct Test
{
    std::string name, datapath;
    SnaxDatapathParams p;
    std::vector<Step> steps;
    std::vector<std::pair<std::string, uint64_t>> pending;  // `set` lines before the next step
};

// A decimal integer as its 64-bit two's complement
static uint64_t bits_of(const std::string &v)
{
    return v[0] == '-' ? (uint64_t)std::stoll(v) : std::stoull(v);
}

static std::vector<int64_t> numbers(const std::string &text)
{
    std::istringstream ss(text);
    std::vector<int64_t> v;
    std::string token;
    while (ss >> token)
    {
        v.push_back(std::strtoll(token.c_str(), nullptr, 0));
    }
    return v;
}

static bool parse(const std::string &path, std::vector<Test> &tests)
{
    std::ifstream in(path);
    if (!in)
    {
        fprintf(stderr, "%s: cannot open\n", path.c_str());
        return false;
    }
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
        if (key == "test")
        {
            tests.emplace_back();
            ok = (bool)(ss >> tests.back().name);
        }
        else if (tests.empty()) { ok = false; }
        else if (key == "datapath") { ok = (bool)(ss >> tests.back().datapath); }
        else if (key == "in")
        {
            std::string name;
            SnaxType t;
            while (ok && ss >> name)
            {
                ok = tb_type_of(name, t);
                tests.back().p.in_types.push_back(t);
            }
        }
        else if (key == "optype" || key == "out")
        {
            std::string name;
            ok = (bool)(ss >> name) && tb_type_of(name, key == "out" ? tests.back().p.out_type
                : tests.back().p.op_type);
        }
        else if (key == "lanes") { ok = (bool)(ss >> tests.back().p.lanes); }
        else if (key == "depth") { ok = (bool)(ss >> tests.back().p.depth); }
        else if (key == "taps") { ok = (bool)(ss >> tests.back().p.taps); }
        else if (key == "accumulate") { int v; ok = (bool)(ss >> v); tests.back().p.accumulate = v; }
        else if (key == "regOut") { int v; ok = (bool)(ss >> v); tests.back().p.reg_out = v; }
        else if (key == "seed") { int v; ok = (bool)(ss >> v); tests.back().p.seed = v; }
        else if (key == "rows") { ok = (bool)(ss >> tests.back().p.rows); }
        else if (key == "k")
        {
            // a one-stream SimdLanes' constant, decimal, kept as its 64-bit two's complement
            std::string v;
            ok = (bool)(ss >> v) && !v.empty();
            if (ok)
            {
                tests.back().p.k = v[0] == '-' ? (uint64_t)std::stoll(v) : std::stoull(v);
                tests.back().p.has_k = true;
            }
        }
        else if (key == "k1" || key == "k2" || key == "k3")
        {
            // axpby's or axpbypcz's slot: baked (k1 V), or read from its CSR (k1 csr), set by
            // `set` lines
            std::string v;
            ok = (bool)(ss >> v) && !v.empty();
            SnaxDatapathParams &q = tests.back().p;
            int i = key[1] - '1';
            bool *has[3] = {&q.has_k1, &q.has_k2, &q.has_k3};
            bool *csr[3] = {&q.k1_csr, &q.k2_csr, &q.k3_csr};
            uint64_t *bits[3] = {&q.k1, &q.k2, &q.k3};
            *has[i] = true;
            if (ok && v == "csr")
            {
                *csr[i] = true;
            }
            else if (ok)
            {
                *bits[i] = bits_of(v);
            }
        }
        else if (key == "d" || key == "lo" || key == "hi")
        {
            // the divisor, the bounds, threshold's hi: baked, decimal, or requant's, qmul's and
            // rqadd's `csr`, set by `set` lines
            std::string v;
            ok = (bool)(ss >> v) && !v.empty();
            SnaxDatapathParams &q = tests.back().p;
            (key == "d" ? q.has_d : key == "lo" ? q.has_lo : q.has_hi) = true;
            if (ok && v == "csr")
            {
                (key == "d" ? q.d_csr : key == "lo" ? q.lo_csr : q.hi_csr) = true;
            }
            else if (ok)
            {
                (key == "d" ? q.d : key == "lo" ? q.lo : q.hi) = bits_of(v);
            }
        }
        else if (key == "stages") { ok = (bool)(ss >> tests.back().p.stages); }
        else if (key == "kcsr")
        {
            // a one-stream SimdLanes' k read from its CSR, set by `set` lines
            tests.back().p.has_k = tests.back().p.k_csr = true;
        }
        else if (key == "set")
        {
            // set SLOT V: the slot's CSR value, given to the datapath before the next step
            std::string slot, v;
            ok = (bool)(ss >> slot >> v) && !v.empty();
            if (ok)
            {
                tests.back().pending.push_back({slot, bits_of(v)});
            }
        }
        else if (key == "op")
        {
            std::string name;
            ok = (bool)(ss >> name);
            tests.back().p.op = -1;
            for (int op = 0; op < SNAX_NB_OPS; op++)
            {
                tests.back().p.op = name == snax_op_names[op] ? op : tests.back().p.op;
            }
            for (int i = 0; i < SNAX_NB_NAMED_OPS; i++)
            {
                tests.back().p.op = name == snax_named_ops[i] ? SNAX_OP_AXPBY + i
                    : tests.back().p.op;
            }
            ok = ok && tests.back().p.op != -1;
        }
        else if (key == "step")
        {
            // step FIRE FIRST READ LANE EN LOAD WSLOT RSLOT [ROW DRAIN] [ADV] : IN0 ; IN1 ...
            // => OUT; DRAIN, the row a bank's output shows, is the Chisel's pin: the class keeps
            // the row its last firing wrote, the same row, so it is read and not given. ADV, a
            // pipelined SimdLanes' adv (its registers move); without it, EN gives adv
            Step s;
            size_t colon = line.find(':'), arrow = line.find("=>");
            ok = colon != std::string::npos && arrow != std::string::npos;
            std::vector<int64_t> e = ok ? numbers(line.substr(4, colon - 4))
                : std::vector<int64_t>();
            ok = ok && e.size() >= 8 && e.size() <= 11;
            if (ok)
            {
                s.en.fire = e[0], s.en.first = e[1], s.en.read = e[2], s.en.lane = e[3];
                s.en.en = e[4], s.en.load = e[5], s.en.wslot = e[6], s.en.rslot = e[7];
                s.en.row = e.size() >= 10 ? e[8] : 0;
                s.en.adv = e.size() % 2 == 1 ? e.back() : e[4];
            }
            if (ok)
            {
                std::string ins = line.substr(colon + 1, arrow - colon - 1);
                size_t at = 0;
                while (true)
                {
                    size_t semi = ins.find(';', at);
                    s.in.push_back(numbers(ins.substr(at, semi == std::string::npos
                        ? std::string::npos : semi - at)));
                    if (semi == std::string::npos)
                    {
                        break;
                    }
                    at = semi + 1;
                }
                s.out = numbers(line.substr(arrow + 2));
            }
            s.sets.swap(tests.back().pending);
            tests.back().steps.push_back(s);
        }
        else { ok = false; }
        if (!ok)
        {
            fprintf(stderr, "%s:%d: cannot read \"%s\"\n", path.c_str(), lineno, raw.c_str());
            return false;
        }
    }
    return true;
}

// A beat's words from its lanes, each of type t
static std::vector<uint64_t> words(const std::vector<int64_t> &lanes, SnaxType t)
{
    std::vector<uint64_t> w((lanes.size() * t.width + 63) / 64, 0);
    for (size_t l = 0; l < lanes.size(); l++)
    {
        snax_lane_set(w.data(), t.width, l, (uint64_t)lanes[l]);
    }
    return w;
}

static int run(const Test &t)
{
    std::string why;
    std::unique_ptr<SnaxDatapath> dp = snax_datapath_new(t.datapath, t.p, &why);
    if (!dp)
    {
        printf("%s: %s refused: %s\n", t.name.c_str(), t.datapath.c_str(), why.c_str());
        return 1;
    }
    int errors = 0;
    for (size_t k = 0; k < t.steps.size(); k++)
    {
        const Step &s = t.steps[k];
        for (const auto &set : s.sets)
        {
            if (!dp->set_scalar(set.first, set.second))
            {
                printf("%s: step %zu: %s has no slot %s from its CSR\n", t.name.c_str(), k,
                    t.datapath.c_str(), set.first.c_str());
                errors++;
            }
        }
        std::vector<std::vector<uint64_t>> beats;
        for (size_t i = 0; i < s.in.size(); i++)
        {
            beats.push_back(words(s.in[i], t.p.in_types[i]));
            beats.back().resize(std::max<size_t>(beats.back().size(), dp->in_words[i]), 0);
        }
        std::vector<const uint64_t *> in;
        for (const auto &b : beats)
        {
            in.push_back(b.data());
        }
        dp->eval(in, s.en);
        // the output's beats (a HaloLink's taps), each in its own words: the step's lanes beat
        // by beat, as many in each
        int beat_words = dp->out_words / dp->out_beats;
        int per = (int)s.out.size() / dp->out_beats;
        int room = beat_words * 64 / t.p.out_type.width;
        int out_lanes = (per < room ? per : room) * dp->out_beats;
        if ((int)s.out.size() != out_lanes)
        {
            printf("%s: step %zu: %zu output lanes expected, the datapath has %d in %d beat(s)\n",
                t.name.c_str(), k, s.out.size(), room * dp->out_beats, dp->out_beats);
            errors++;
        }
        for (int l = 0; l < out_lanes; l++)
        {
            uint64_t got = snax_lane_get(dp->out().data() + l / per * beat_words,
                t.p.out_type.width, l % per);
            uint64_t want = (uint64_t)s.out[l] & snax_lane_mask(t.p.out_type.width);
            if (got != want)
            {
                printf("%s: step %zu: lane %d is 0x%lx, expected 0x%lx\n", t.name.c_str(), k, l,
                    (unsigned long)got, (unsigned long)want);
                errors++;
            }
        }
        dp->commit(s.en);
    }
    return errors;
}

struct RegistryCase { const char *name; SnaxDatapathParams p; bool builds; int latency, span; };

// The encoder's registry cases written apart from check_registry's (a cross-check): iexp two
// inputs, k1 (not 0), k2 and k3 baked; recip one input, k baked or from its CSR; qmul and rqadd
// two inputs, d, lo and hi baked or from their CSRs (a CSR's d is not checked when built: it
// comes at each start); d, lo and hi from CSRs no other op's; stages any op's, its latency; the
// folds' max
static std::vector<RegistryCase> encoder_registry_cases()
{
    const SnaxType i64 = {64, true};
    SnaxDatapathParams two, one, one_k, serial, iexp, iexp_csr, iexp_k1_0, recip, recip_no_k,
        recip_s4, qmul, qmul_csr, qmul_no_hi, rqadd_k, add_d_csr, add_s3, stages_neg, tree_max,
        tree_mul, serial_max;
    two.in_types = {i64, i64};
    one.in_types = {i64};
    one_k.in_types = {i64};
    one_k.has_k = true;
    serial.in_types = {i64};
    serial.lanes = 4;
    iexp = two;
    iexp.op = SNAX_OP_IEXP;
    iexp.has_k1 = iexp.has_k2 = iexp.has_k3 = true;
    iexp.k1 = 11;
    iexp_csr = iexp;
    iexp_csr.k1_csr = true;
    iexp_k1_0 = iexp;
    iexp_k1_0.k1 = 0;
    recip = one_k;
    recip.op = SNAX_OP_RECIP;
    recip_no_k = one;
    recip_no_k.op = SNAX_OP_RECIP;
    recip_s4 = recip;
    recip_s4.k_csr = true;
    recip_s4.stages = 4;
    qmul = two;
    qmul.op = SNAX_OP_QMUL;
    qmul.has_d = qmul.has_lo = qmul.has_hi = true;
    qmul_csr = qmul;
    qmul_csr.d_csr = qmul_csr.lo_csr = qmul_csr.hi_csr = true;
    qmul_csr.d = 3;
    qmul_no_hi = qmul;
    qmul_no_hi.has_hi = false;
    rqadd_k = qmul;
    rqadd_k.op = SNAX_OP_RQADD;
    rqadd_k.has_k = true;
    add_d_csr = two;
    add_d_csr.has_d = add_d_csr.d_csr = true;
    add_s3 = two;
    add_s3.stages = 3;
    stages_neg = two;
    stages_neg.stages = -1;
    tree_max = one;
    tree_max.op = SNAX_OP_MAX;
    tree_mul = one;
    tree_mul.op = SNAX_OP_MUL;
    serial_max = serial;
    serial_max.op = SNAX_OP_MAX;
    return {
        {"SimdLanes", iexp, true, 0, 1}, {"SimdLanes", iexp_csr, false, 0, 0},
        {"SimdLanes", iexp_k1_0, false, 0, 0}, {"SimdLanes", recip, true, 0, 1},
        {"SimdLanes", recip_no_k, false, 0, 0}, {"SimdLanes", recip_s4, true, 4, 1},
        {"SimdLanes", qmul, true, 0, 1}, {"SimdLanes", qmul_csr, true, 0, 1},
        {"SimdLanes", qmul_no_hi, false, 0, 0}, {"SimdLanes", rqadd_k, false, 0, 0},
        {"SimdLanes", add_d_csr, false, 0, 0}, {"SimdLanes", add_s3, true, 3, 1},
        {"SimdLanes", stages_neg, false, 0, 0}, {"TreeAccumulate", tree_max, true, 1, 1},
        {"TreeAccumulate", tree_mul, false, 0, 0}, {"SerialAccumulate", serial_max, true, 1, 4},
    };
}

// The registry: each catalogue name builds; the wrong shapes are refused
static int check_registry(int *count)
{
    const SnaxType i64 = {64, true};
    using Case = RegistryCase;
    SnaxDatapathParams two, one, plain, plain_bad, serial, link, one_k, two_k, axpby,
        axpby_no_k1, add_k1, mac_seed, mac_seed_bad, two_seed, plain_seed, bank, bank_seed,
        bank_plain, bank_none, xyz, xyz_two, xyz_d3, xyz_no_d, requant, requant_no_lo, requant_k,
        threshold, threshold_no_k, two_d, halo, halo_one, halo_w1, iexp, iexp_no_k3, iexp_k1r,
        iexp_k1_0, recip, recip_no_k, qmul, qmul_d3, qmul_no_hi, two_dr, tree_max, tree_min,
        serial_max, two_s2;
    two.in_types = {i64, i64};
    one.in_types = {i64};
    one_k.in_types = {i64};
    one_k.has_k = true;
    two_k = two;
    two_k.has_k = true;
    axpby = two;
    axpby.op = SNAX_OP_AXPBY;
    axpby.has_k1 = axpby.k1_csr = true;
    axpby_no_k1 = two;
    axpby_no_k1.op = SNAX_OP_AXPBY;
    add_k1 = two;
    add_k1.has_k1 = true;
    plain.in_types = {i64, i64, i64};
    plain.accumulate = false;
    plain.reg_out = true;
    plain_bad = plain;
    plain_bad.in_types[2] = {32, true};
    serial.in_types = {i64};
    serial.lanes = 4;
    link.in_types = {i64};
    link.depth = 2;
    // a seeded Mac: a, b and the seed of out's type; not plain, not without its seed; two
    // inputs seeded: a lane fold's a and seed, which a Mac, SimdLanes, LaneAccumulate refuse
    mac_seed.in_types = {i64, i64, i64};
    mac_seed.seed = true;
    mac_seed_bad = mac_seed;
    mac_seed_bad.in_types[2] = {32, true};
    two_seed = two;
    two_seed.seed = true;
    plain_seed = plain;
    plain_seed.seed = true;
    // a bank: an accumulating Mac's, seeded or not; none at rows 0
    bank = two;
    bank.rows = 4;
    bank_seed = mac_seed;
    bank_seed.rows = 2;
    bank_plain = plain;
    bank_plain.rows = 2;
    bank_none = two;
    bank_none.rows = 0;
    // axpbypcz: three inputs, d baked (a power of two), each k baked, from its CSR or unset;
    // requant: one input, d, lo and hi; threshold: one input, k and hi; d on no other op
    xyz.in_types = {i64, i64, i64};
    xyz.op = SNAX_OP_AXPBYPCZ;
    xyz.has_d = true;
    xyz.d = 4;
    xyz.has_k3 = xyz.k3_csr = true;
    xyz_two = xyz;
    xyz_two.in_types = {i64, i64};
    xyz_d3 = xyz;
    xyz_d3.d = 3;
    xyz_no_d = xyz;
    xyz_no_d.has_d = false;
    requant.in_types = {i64};
    requant.op = SNAX_OP_REQUANT;
    requant.has_d = requant.has_lo = requant.has_hi = true;
    requant_no_lo = requant;
    requant_no_lo.has_lo = false;
    requant_k = requant;
    requant_k.has_k = true;
    threshold.in_types = {i64};
    threshold.op = SNAX_OP_THRESHOLD;
    threshold.has_k = threshold.k_csr = threshold.has_hi = true;
    threshold_no_k = threshold;
    threshold_no_k.has_k = threshold_no_k.k_csr = false;
    two_d = two;
    two_d.has_d = true;
    // a halo link: taps 2 or more, its one input of the link's dtype
    halo.in_types = {{8, false}};
    halo.out_type = {8, false};
    halo.lanes = 8;
    halo.taps = 3;
    halo_one = halo;
    halo_one.taps = 1;
    halo_w1 = halo;
    halo_w1.lanes = 1;
    // the encoder's: iexp, two inputs, k1 (at least 1), k2 and k3 baked; recip, one input, k,
    // pipelined over 4 stages (latency 4); qmul, d from its CSR, lo and hi baked, a baked d a
    // power of two, hi needed; d from a CSR on no other op; the folds at max, not min; any op
    // over stages
    iexp = two;
    iexp.op = SNAX_OP_IEXP;
    iexp.has_k1 = iexp.has_k2 = iexp.has_k3 = true;
    iexp.k1 = 11;
    iexp_no_k3 = iexp;
    iexp_no_k3.has_k3 = false;
    iexp_k1r = iexp;
    iexp_k1r.k1_csr = true;
    iexp_k1_0 = iexp;
    iexp_k1_0.k1 = 0;
    recip = one_k;
    recip.op = SNAX_OP_RECIP;
    recip.stages = 4;
    recip_no_k = one;
    recip_no_k.op = SNAX_OP_RECIP;
    qmul = two;
    qmul.op = SNAX_OP_QMUL;
    qmul.has_d = qmul.d_csr = qmul.has_lo = qmul.has_hi = true;
    qmul_d3 = qmul;
    qmul_d3.d_csr = false;
    qmul_d3.d = 3;
    qmul_no_hi = qmul;
    qmul_no_hi.has_hi = false;
    two_dr = two;
    two_dr.has_d = two_dr.d_csr = true;
    tree_max = one;
    tree_max.op = SNAX_OP_MAX;
    tree_min = one;
    tree_min.op = SNAX_OP_MIN;
    serial_max = serial;
    serial_max.op = SNAX_OP_MAX;
    two_s2 = two;
    two_s2.stages = 2;
    std::vector<Case> cases = {
        {"SimdLanes", iexp, true, 0, 1}, {"SimdLanes", iexp_no_k3, false, 0, 0},
        {"SimdLanes", iexp_k1r, false, 0, 0}, {"SimdLanes", iexp_k1_0, false, 0, 0},
        {"SimdLanes", recip, true, 4, 1}, {"SimdLanes", recip_no_k, false, 0, 0},
        {"SimdLanes", qmul, true, 0, 1}, {"SimdLanes", qmul_d3, false, 0, 0},
        {"SimdLanes", qmul_no_hi, false, 0, 0}, {"SimdLanes", two_dr, false, 0, 0},
        {"TreeAccumulate", tree_max, true, 1, 1}, {"TreeAccumulate", tree_min, false, 0, 0},
        {"SerialAccumulate", serial_max, true, 1, 4}, {"SimdLanes", two_s2, true, 2, 1},
        {"SimdLanes", two, true, 0, 1}, {"SimdLanes", one_k, true, 0, 1},
        {"SimdLanes", xyz, true, 0, 1}, {"SimdLanes", xyz_two, false, 0, 0},
        {"SimdLanes", xyz_d3, false, 0, 0}, {"SimdLanes", xyz_no_d, false, 0, 0},
        {"SimdLanes", requant, true, 0, 1}, {"SimdLanes", requant_no_lo, false, 0, 0},
        {"SimdLanes", requant_k, false, 0, 0}, {"SimdLanes", threshold, true, 0, 1},
        {"SimdLanes", threshold_no_k, false, 0, 0}, {"SimdLanes", two_d, false, 0, 0},
        {"SimdLanes", one, false, 0, 0}, {"SimdLanes", two_k, false, 0, 0},
        {"SimdLanes", axpby, true, 0, 1}, {"SimdLanes", axpby_no_k1, false, 0, 0},
        {"SimdLanes", add_k1, false, 0, 0},
        {"TreeAccumulate", one, true, 1, 1},
        {"Mac", two, true, 1, 1}, {"Mac", plain, true, 1, 1}, {"Mac", plain_bad, false, 0, 0},
        {"Mac", one, false, 0, 0}, {"Mac", mac_seed, true, 1, 1},
        {"Mac", mac_seed_bad, false, 0, 0}, {"Mac", two_seed, false, 0, 0},
        {"Mac", plain_seed, false, 0, 0}, {"SimdLanes", two_seed, false, 0, 0},
        {"Mac", bank, true, 1, 1}, {"Mac", bank_seed, true, 1, 1},
        {"Mac", bank_plain, false, 0, 0}, {"Mac", bank_none, false, 0, 0},
        {"LaneAccumulate", two_seed, false, 0, 0}, {"TreeAccumulate", two_seed, true, 1, 1},
        {"SerialAccumulate", serial, true, 1, 4},
        {"LaneAccumulate", one, true, 1, 1}, {"LaneAccumulate", two, false, 0, 0},
        {"LinkBuffer", link, true, 1, 1}, {"FifoBlock", one, false, 0, 0},
        {"HaloLink", halo, true, 0, 1}, {"HaloLink", halo_w1, true, 0, 1},
        {"HaloLink", halo_one, false, 0, 0}, {"HaloLink", two, false, 0, 0},
    };
    for (const Case &c : encoder_registry_cases())
    {
        cases.push_back(c);
    }
    int errors = 0;
    *count = cases.size();
    for (const Case &c : cases)
    {
        std::string why;
        std::unique_ptr<SnaxDatapath> dp = snax_datapath_new(c.name, c.p, &why);
        if ((bool)dp != c.builds || (dp && (dp->latency != c.latency || dp->span != c.span)))
        {
            printf("registry: %s %s (L %d, span %d), expected %s (L %d, span %d)\n", c.name,
                dp ? "built" : ("refused: " + why).c_str(), dp ? dp->latency : 0,
                dp ? dp->span : 0, c.builds ? "built" : "refused", c.latency, c.span);
            errors++;
        }
    }
    // a seed's lanes: the unit's on a Mac, one on a fold that sums its lanes
    struct Lanes { const char *name; int lanes, want; };
    for (const Lanes &c : std::vector<Lanes>{{"Mac", 8, 8}, {"TreeAccumulate", 4, 1},
             {"SerialAccumulate", 4, 1}, {"FifoBlock", 4, 0}})
    {
        int got = snax_seed_lanes(c.name, c.lanes);
        if (got != c.want)
        {
            printf("registry: %s's seed at %d lanes has %d, expected %d\n", c.name, c.lanes, got,
                c.want);
            errors++;
        }
        (*count)++;
    }
    return errors;
}

// snax_types.hpp's arithmetic, which the classes run, on fixed vectors
// worked by hand: the edges the NumPy vectors (int32 and int64, add and mul)
// do not reach

// The op table on fixed vectors: wrapping, and min and max signed or not
static int check_ops(int *count)
{
    struct Vector { int op; SnaxType t; uint64_t a, b, r; };
    static const Vector vectors[] = {
        {SNAX_OP_ADD, {8, false}, 0xFF, 0x01, 0x00},
        {SNAX_OP_ADD, {64, false}, ~0ull, 2, 1},
        {SNAX_OP_SUB, {8, false}, 0x00, 0x01, 0xFF},
        {SNAX_OP_SUB, {32, false}, 5, 7, 0xFFFFFFFE},
        {SNAX_OP_MUL, {16, false}, 0x100, 0x100, 0x0000},
        {SNAX_OP_MUL, {64, false}, 0x100000000ull, 0x100000001ull, 0x100000000ull},
        {SNAX_OP_AND, {8, false}, 0xF0, 0x3C, 0x30},
        {SNAX_OP_OR, {8, false}, 0xF0, 0x3C, 0xFC},
        {SNAX_OP_XOR, {8, false}, 0xF0, 0x3C, 0xCC},
        {SNAX_OP_MIN, {8, false}, 0x80, 0x01, 0x01},
        {SNAX_OP_MIN, {8, true}, 0x80, 0x01, 0x80},
        {SNAX_OP_MAX, {32, false}, 0xFFFFFFFF, 1, 0xFFFFFFFF},
        {SNAX_OP_MAX, {32, true}, 0xFFFFFFFF, 1, 1},
        {SNAX_OP_MIN, {64, true}, 0x8000000000000000ull, 0, 0x8000000000000000ull},
        {SNAX_OP_MAX, {16, true}, 0x7FFF, 0x8000, 0x7FFF},
        // Operands wider than width are cut to it first
        {SNAX_OP_ADD, {8, false}, 0x1FF, 0x101, 0x00},
    };
    int errors = 0;
    *count = sizeof(vectors) / sizeof(vectors[0]);
    for (const Vector &v : vectors)
    {
        uint64_t r = snax_op_compute(v.op, v.t, v.a, v.b);
        if (r != v.r)
        {
            printf("ops: %s %s 0x%lx 0x%lx = 0x%lx, expected 0x%lx\n",
                snax_op_names[v.op], snax_type_name(v.t).c_str(),
                (unsigned long)v.a, (unsigned long)v.b, (unsigned long)r, (unsigned long)v.r);
            errors++;
        }
    }
    return errors;
}

// A fold's tree on fixed vectors: halves first, wrapping, one lane as it is
static int check_tree(int *count)
{
    struct Vector { int op; SnaxType t; std::vector<uint64_t> lanes; uint64_t r; };
    static const Vector vectors[] = {
        {SNAX_OP_ADD, {64, false}, {7}, 7},
        {SNAX_OP_ADD, {64, false}, {1, 2, 3, 4}, 10},
        {SNAX_OP_ADD, {64, false}, {~0ull, 1, 2, 3}, 5},
        {SNAX_OP_ADD, {8, false}, {0x80, 0x80, 0x01, 0x02}, 0x03},
        {SNAX_OP_ADD, {64, false}, {1, 2, 3}, 6},
        // (a0 - a1) - (a2 - a3): the order of the halves
        {SNAX_OP_SUB, {64, false}, {10, 4, 3, 1}, 4},
        {SNAX_OP_MIN, {64, true}, {5, ~0ull, 3, 2}, ~0ull},
        {SNAX_OP_MAX, {64, false}, {5, ~0ull, 3, 2}, ~0ull},
    };
    int errors = 0;
    *count = sizeof(vectors) / sizeof(vectors[0]);
    for (const Vector &v : vectors)
    {
        uint64_t r = snax_op_tree(v.op, v.t, v.lanes.data(), v.lanes.size());
        if (r != v.r)
        {
            printf("tree: %s %s over %zu lanes = 0x%lx, expected 0x%lx\n",
                snax_op_names[v.op], snax_type_name(v.t).c_str(), v.lanes.size(),
                (unsigned long)r, (unsigned long)v.r);
            errors++;
        }
    }
    return errors;
}

// NumPy's result types (np.result_type) on fixed pairs; ok false, refused
static int check_types(int *count)
{
    struct Vector { SnaxType a, b; bool ok; SnaxType r; };
    static const Vector vectors[] = {
        {{8, true}, {8, false}, true, {16, true}},
        {{32, true}, {32, false}, true, {64, true}},
        {{16, true}, {8, false}, true, {16, true}},
        {{8, true}, {32, true}, true, {32, true}},
        {{8, false}, {16, false}, true, {16, false}},
        // NumPy gives float64
        {{64, true}, {64, false}, false, {0, false}},
    };
    int errors = 0;
    *count = sizeof(vectors) / sizeof(vectors[0]);
    for (const Vector &v : vectors)
    {
        SnaxType r;
        bool ok = snax_op_result_type(v.a, v.b, &r);
        if (ok != v.ok || (ok && (r.width != v.r.width || r.is_signed != v.r.is_signed)))
        {
            printf("types: %s, %s = %s, expected %s\n", snax_type_name(v.a).c_str(),
                snax_type_name(v.b).c_str(),
                ok ? snax_type_name(r).c_str() : "refused",
                v.ok ? snax_type_name(v.r).c_str() : "refused");
            errors++;
        }
    }
    return errors;
}

// Whole beats on fixed vectors, the 64-bit channel words lane 0 lowest: an
// elementwise op (a op b at their result type, cast to out), or a fold
// (folds firings of the same beat a into one output word). Those the NumPy
// vectors cover are not here: add int32 -> int32 (simd_add_int32_w8),
// a fold add int32 -> int64 (tree_int32_to_int64_w4)
static int check_beats(int *count)
{
    struct Vector
    {
        const char *name;
        int op;
        int lanes;
        int folds;          // 0: elementwise
        SnaxType a_t, b_t, out_t;
        std::vector<uint64_t> a, b, out;
    };
    const SnaxType i8 = {8, true}, u8 = {8, false}, i16 = {16, true}, i32 = {32, true},
        i64 = {64, true};
    const std::vector<uint64_t> add2_a = {0x00000005fffffffdull, 0xffffffff00000007ull,
        0x7fffffff00000064ull, 0x0000000080000000ull};
    const std::vector<uint64_t> ones32(4, 0x0000000100000001ull);
    const Vector vectors[] = {
        {"1 mul int32 -> int64", SNAX_OP_MUL, 4, 0, i32, i32, i64,
            {0xfffffffe00000003ull, 0xfffffffb7fffffffull},
            {0x0000000700000004ull, 0xffffffff00000002ull},
            {0x000000000000000cull, 0xfffffffffffffff2ull, 0xfffffffffffffffeull,
                0x0000000000000005ull}},
        {"2b add int32 -> int64", SNAX_OP_ADD, 8, 0, i32, i32, i64, add2_a, ones32,
            {0xfffffffffffffffeull, 0x6, 0x8, 0x0, 0x65, 0xffffffff80000000ull,
                0xffffffff80000001ull, 0x1}},
        {"3 mul int8 -> int32", SNAX_OP_MUL, 8, 0, i8, i8, i32,
            {0x000000000780fd64ull}, {0x00000000fe800503ull},
            {0xfffffff10000002cull, 0xfffffff200000000ull, 0x0, 0x0}},
        {"5 fold add int8 -> int32", SNAX_OP_ADD, 8, 1, i8, {}, i32,
            {0x00000000f200f12cull}, {}, {0x000000000000000full}},
        {"6a fold add int8 -> int32", SNAX_OP_ADD, 8, 1, i8, {}, i32,
            {0x00000000000005fdull}, {}, {0x2}},
        {"6b fold add uint8 -> int32", SNAX_OP_ADD, 8, 1, u8, {}, i32,
            {0x00000000000005fdull}, {}, {0x102}},
        {"7a max int8 -> int32", SNAX_OP_MAX, 8, 0, i8, i8, i32, {0x90}, {0x0},
            {0x0, 0x0, 0x0, 0x0}},
        {"7b max uint8 -> int32", SNAX_OP_MAX, 8, 0, u8, u8, i32, {0x90}, {0x0},
            {0x90, 0x0, 0x0, 0x0}},
        {"7c fold max int8 -> int16", SNAX_OP_MAX, 8, 1, i8, {}, i16,
            {0x0000000000001090ull}, {}, {0x10}},
        {"7d fold max uint8 -> int16", SNAX_OP_MAX, 8, 1, u8, {}, i16,
            {0x0000000000001090ull}, {}, {0x90}},
        {"8 add int8 + uint8 -> int16", SNAX_OP_ADD, 8, 0, i8, u8, i16,
            {0xffffffffffffffffull}, {0xffffffffffffffffull},
            {0x00fe00fe00fe00feull, 0x00fe00fe00fe00feull}},
        {"9 add int32 -> int16", SNAX_OP_ADD, 4, 0, i32, i32, i16,
            {0xffffffff00011170ull, 0x7fffffff00000005ull}, ones32,
            {0x0000000600001171ull}},
    };
    int errors = 0;
    *count = sizeof(vectors) / sizeof(vectors[0]);
    for (const Vector &v : vectors)
    {
        std::vector<uint64_t> out;
        if (v.folds == 0)
        {
            out.assign(v.lanes * v.out_t.width / 64, 0);
            snax_op_elementwise(v.op, v.lanes, v.a_t, v.b_t, v.out_t, v.a.data(), v.b.data(),
                out.data());
        }
        else
        {
            uint64_t acc = 0;
            for (int n = 0; n < v.folds; n++)
            {
                acc = snax_op_fold(v.op, v.lanes, v.a_t, v.out_t, v.a.data(), n == 0, acc);
            }
            out.assign(1, acc);
        }
        if (out != v.out)
        {
            printf("beats: %s =", v.name);
            for (uint64_t w : out)
            {
                printf(" 0x%016lx", (unsigned long)w);
            }
            printf(", expected");
            for (uint64_t w : v.out)
            {
                printf(" 0x%016lx", (unsigned long)w);
            }
            printf("\n");
            errors++;
        }
    }
    return errors;
}

int main(int argc, char **argv)
{
    if (argc != 2)
    {
        fprintf(stderr, "usage: %s VECTORS\n", argv[0]);
        return 2;
    }
    std::vector<Test> tests;
    if (!parse(argv[1], tests))
    {
        return 2;
    }
    TbTally tally;
    int count;
    int reg_errors = check_registry(&count);
    printf("%s registry: %d cases\n", reg_errors ? "FAIL" : "PASS", count);
    tally.add(reg_errors);
    for (auto check : {std::make_pair("ops", check_ops), std::make_pair("tree", check_tree),
        std::make_pair("types", check_types), std::make_pair("beats", check_beats)})
    {
        int errors = check.second(&count);
        printf("%s %s: %d vectors\n", errors ? "FAIL" : "PASS", check.first, count);
        tally.add(errors);
    }
    for (const Test &t : tests)
    {
        int errors = run(t);
        printf("%s %s: %s, %zu steps\n", errors ? "FAIL" : "PASS", t.name.c_str(),
            t.datapath.c_str(), t.steps.size());
        tally.add(errors);
    }
    return tally.finish();
}
