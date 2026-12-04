/*
 * Copyright 2026 KU Leuven.
 * Licensed under the Apache License, Version 2.0, see LICENSE for details.
 * SPDX-License-Identifier: Apache-2.0
 */

// A streamer mover's spatial address split (AddressGenUnit.scala) and its
// channel enables, plain C++ so the streamer (snax_streamer.cpp) and the port
// mux's testbench (tests/snax/port_mux/) run the same code. Channel c is split
// over the spatial bounds fastest first, c = i0 + B0 i1 + B0 B1 i2 + ..., and
// its offset from the group's address is i0 s0 + i1 s1 + ... (unsigned,
// wrapping as the AGU's adder does). ENABLED_CHANNEL is ceil(num_channel / 32)
// CSRs, bit c % 32 of CSR c / 32 channel c's.

#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>


static inline uint32_t snax_spatial_offset(const std::vector<uint32_t> &bounds,
    const std::vector<uint32_t> &strides, uint32_t channel)
{
    uint32_t offset = 0;
    uint32_t remainder = channel;
    for (size_t j = 0; j < bounds.size(); j++)
    {
        offset += strides[j] * (remainder % bounds[j]);
        remainder /= bounds[j];
    }
    return offset;
}


// Channel c is on: its bit of ENABLED_CHANNEL, whose first CSR is regs[0]
static inline bool snax_channel_on(const uint32_t *regs, uint32_t channel)
{
    return (regs[channel / 32] >> (channel % 32)) & 1;
}
