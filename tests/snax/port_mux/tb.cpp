/*
 * Copyright 2026 KU Leuven.
 * Licensed under the Apache License, Version 2.0, see LICENSE for details.
 * SPDX-License-Identifier: Apache-2.0
 */

// SnaxPortMuxRule (snax/snax_port_mux.hpp) against hand-worked cases, g++
// only (README.md). The setting is mvt_v1_2's shared streamer at W = 8:
// groups dot (0) and vadd (1); movers reader0 (8),
// reader1 (8), writer0 (8); dot's ports vmul.a, vmul.b on the readers and
// vsum.out (1 channel) on the writer, vadd's vadd.a, vadd.b, vadd.out (8).
// Then a run of n words on a mover of 1 x 3 x k, laid as a shared mover's
// user of another shape, with the streamer's address split and enables
// (snax_agu.hpp). Exit 1 on a difference.

#include <cstdio>
#include <vector>
#include "snax_agu.hpp"
#include "snax_port_mux.hpp"


static int failures = 0;

#define CHECK(cond)                                                     \
    do                                                                  \
    {                                                                   \
        if (!(cond))                                                    \
        {                                                               \
            printf("line %d: %s\n", __LINE__, #cond);                   \
            failures++;                                                 \
        }                                                               \
    } while (0)


static bool refused(int nb_groups, std::vector<SnaxMuxMover> movers,
    std::vector<SnaxMuxPort> ports)
{
    try
    {
        SnaxPortMuxRule(nb_groups, movers, ports);
    }
    catch (const std::invalid_argument &)
    {
        return true;
    }
    return false;
}


// A run of n words at stride t bytes on a reader and a writer of spatial bounds 1 x 3 x k (the
// depthwise's window, group 0's, k raised to fit), group 1's port: the program's nested strides
// s = t, t B0, t B0 B1 (one channel: 0) and ENABLED_CHANNEL (1 << n) - 1 by 32-bit CSR, the
// highest word first, as snax-forge's lower/c.py writes them. Every channel's offset and enable, then the user's
// words through the mux: read, its i-th is the word at i t; written, only those words change.
static void run_on_mover(uint32_t k, uint32_t n, uint32_t t)
{
    const std::vector<uint32_t> bounds = {1, 3, k};
    const uint32_t channels = 3 * k;
    std::vector<uint32_t> strides;
    uint32_t step = t;
    for (uint32_t b : bounds)
    {
        strides.push_back(n == 1 ? 0 : step);
        step *= b;
    }
    std::vector<uint32_t> mask((channels + 31) / 32, 0);
    for (uint32_t c = 0; c < n; c++)
    {
        mask[mask.size() - 1 - c / 32] |= 1u << (c % 32);
    }
    for (uint32_t c = 0; c < channels; c++)
    {
        uint32_t offset = snax_spatial_offset(bounds, strides, c);
        bool on = snax_channel_on(mask.data(), channels, c);
        if (on != (c < n) || (on && offset != (n == 1 ? 0 : c * t)))
        {
            printf("k %u, n %u, t %u: channel %u at %u, %s\n", k, n, t, c, offset,
                on ? "on" : "off");
            failures++;
        }
    }

    // Memory of 64-bit words, the run from word 4
    const uint32_t base = 32;
    std::vector<uint64_t> mem(base / 8 + channels * (t / 8) + 8);
    for (size_t i = 0; i < mem.size(); i++)
    {
        mem[i] = 1000 + i;
    }
    SnaxPortMuxRule rule(2, {{true, (int)channels}, {false, (int)channels}},
        {{0, 0, (int)channels}, {0, 1, (int)channels}, {1, 0, (int)n}, {1, 1, (int)n}});
    rule.reset();
    CHECK(rule.select(1, false) == SNAX_MUX_OK);

    // Read: a lane off puts a 0 word in the beat
    std::vector<uint64_t> wide(channels), beat(n);
    for (uint32_t c = 0; c < channels; c++)
    {
        uint32_t at = base + snax_spatial_offset(bounds, strides, c);
        wide[c] = snax_channel_on(mask.data(), channels, c) ? mem[at / 8] : 0;
    }
    rule.to_port(2, wide.data(), beat.data());
    for (uint32_t i = 0; i < n; i++)
    {
        CHECK(beat[i] == mem[(base + i * t) / 8]);
    }

    // Write: a lane off drops its word
    std::vector<uint64_t> after = mem;
    for (uint32_t i = 0; i < n; i++)
    {
        beat[i] = 5000 + i;
    }
    rule.to_mover(3, beat.data(), wide.data());
    for (uint32_t c = 0; c < channels; c++)
    {
        if (snax_channel_on(mask.data(), channels, c))
        {
            after[(base + snax_spatial_offset(bounds, strides, c)) / 8] = wide[c];
        }
    }
    for (size_t w = 0; w < mem.size(); w++)
    {
        bool in_run = w * 8 >= base && (w * 8 - base) % t == 0 && (w * 8 - base) / t < n;
        CHECK(after[w] == (in_run ? 5000 + (w * 8 - base) / t : mem[w]));
    }
}


int main()
{
    enum { VMUL_A, VMUL_B, VSUM_OUT, VADD_A, VADD_B, VADD_OUT };
    std::vector<SnaxMuxMover> movers = {{true, 8}, {true, 8}, {false, 8}};
    std::vector<SnaxMuxPort> ports = {
        {0, 0, 8}, {0, 1, 8}, {0, 2, 1},    // dot
        {1, 0, 8}, {1, 1, 8}, {1, 2, 8},    // vadd
    };
    SnaxPortMuxRule rule(2, movers, ports);
    rule.reset();

    // After reset group 0 is selected: dot's ports pass, vadd's are fatal
    CHECK(rule.selected() == 0);
    CHECK(rule.check(VMUL_A, false, 64) == SNAX_MUX_OK);
    CHECK(rule.check(VMUL_B, false, 0) == SNAX_MUX_OK);
    CHECK(rule.check(VSUM_OUT, true, 8) == SNAX_MUX_OK);
    CHECK(rule.check(VADD_A, false, 0) == SNAX_MUX_NOT_SELECTED);
    CHECK(rule.check(VADD_OUT, true, 64) == SNAX_MUX_NOT_SELECTED);

    // Direction and size: a port's own beat or a probe, never the mover's size for a narrow one
    CHECK(rule.check(VMUL_A, true, 64) == SNAX_MUX_WRONG_ACCESS);
    CHECK(rule.check(VSUM_OUT, false, 8) == SNAX_MUX_WRONG_ACCESS);
    CHECK(rule.check(VSUM_OUT, true, 64) == SNAX_MUX_WRONG_ACCESS);
    CHECK(rule.check(VMUL_A, false, 32) == SNAX_MUX_WRONG_ACCESS);

    // The mover's access: a probe stays a probe, a beat is the mover's 8 words
    CHECK(rule.mover_of(VSUM_OUT) == 2 && rule.mover_of(VADD_B) == 1);
    CHECK(rule.mover_size(VSUM_OUT, 0) == 0);
    CHECK(rule.mover_size(VSUM_OUT, 8) == 64);

    // vsum's one-word sum goes to writer0's lane 0, its other 7 lanes 0
    uint64_t sum = 0x1234;
    uint64_t wide[8];
    for (uint64_t &w : wide)
    {
        w = 0xdead;
    }
    rule.to_mover(VSUM_OUT, &sum, wide);
    CHECK(wide[0] == 0x1234);
    for (int l = 1; l < 8; l++)
    {
        CHECK(wide[l] == 0);
    }

    // Selecting: refused while the streamer is busy and past the last group, kept after
    CHECK(rule.select(1, true) == SNAX_MUX_BUSY && rule.selected() == 0);
    CHECK(rule.select(2, false) == SNAX_MUX_NO_GROUP && rule.selected() == 0);
    CHECK(rule.select(1, false) == SNAX_MUX_OK && rule.selected() == 1);

    // vadd selected: its ports pass, dot's are fatal
    CHECK(rule.check(VADD_A, false, 64) == SNAX_MUX_OK);
    CHECK(rule.check(VADD_OUT, true, 64) == SNAX_MUX_OK);
    CHECK(rule.check(VMUL_A, false, 0) == SNAX_MUX_NOT_SELECTED);
    CHECK(rule.check(VSUM_OUT, true, 8) == SNAX_MUX_NOT_SELECTED);

    // A full-width beat both ways, word for word
    uint64_t in[8], out[8];
    for (int l = 0; l < 8; l++)
    {
        in[l] = 100 + l;
    }
    rule.to_port(VADD_A, in, out);
    rule.to_mover(VADD_OUT, out, wide);
    for (int l = 0; l < 8; l++)
    {
        CHECK(out[l] == (uint64_t)(100 + l) && wide[l] == (uint64_t)(100 + l));
    }

    // A narrow reader port: its first words only (dot 1's shared reader, 4 of a mover's 8)
    SnaxPortMuxRule narrow(2, {{true, 8}}, {{0, 0, 8}, {1, 0, 4}});
    narrow.reset();
    CHECK(narrow.select(1, false) == SNAX_MUX_OK);
    uint64_t four[4] = {0, 0, 0, 0};
    narrow.to_port(1, in, four);
    for (int l = 0; l < 4; l++)
    {
        CHECK(four[l] == (uint64_t)(100 + l));
    }
    CHECK(narrow.check(1, false, 32) == SNAX_MUX_OK);
    CHECK(narrow.check(1, false, 64) == SNAX_MUX_WRONG_ACCESS);

    // Runs on a mover of three spatial dimensions: the default ds_cnn_v1_1's reader0 (1 x 3 x 3:
    // the conv's seed 8 words, the pool's 1) and at KWS's size (1 x 3 x 11: the conv's bias 32
    // words in a row, the pointwise's weights 8); a stride of a word and of a row of 8 words
    for (uint32_t t : {8u, 64u})
    {
        for (uint32_t n : {1u, 2u, 4u, 8u, 9u})
        {
            run_on_mover(3, n, t);
        }
        for (uint32_t n : {1u, 8u, 9u, 32u, 33u})
        {
            run_on_mover(11, n, t);
        }
    }

    // Reset selects group 0 again
    rule.reset();
    CHECK(rule.selected() == 0);

    // Configurations that cannot be
    CHECK(refused(0, movers, {}));
    CHECK(refused(2, movers, {{2, 0, 8}}));         // no group 2
    CHECK(refused(2, movers, {{0, 3, 8}}));         // no mover 3
    CHECK(refused(2, movers, {{0, 0, 9}}));         // wider than its mover
    CHECK(refused(2, movers, {{0, 0, 0}}));         // no channel
    CHECK(refused(2, movers, {{0, 0, 8}, {0, 0, 4}}));  // two of dot's ports on reader0
    CHECK(!refused(2, movers, ports));

    if (failures)
    {
        printf("%d differences\n", failures);
        return 1;
    }
    printf("OK\n");
    return 0;
}
