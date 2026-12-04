/*
 * Copyright 2026 KU Leuven.
 * Licensed under the Apache License, Version 2.0, see LICENSE for details.
 * SPDX-License-Identifier: Apache-2.0
 */

// The integer types and the per-lane arithmetic every SNAX datapath runs
// (snax_datapath.hpp) and the tests check: NumPy's arithmetic on integer types
// (SnaxType: 8 to 64 bits, signed or not), each port with its own. A port of W
// lanes of b bits takes W * b / 64 channel words, lane l at bits
// [l * b, (l + 1) * b) of them side by side (the wire slice). A SimdLanes
// op runs per lane at T, the result type of its two inputs' types
// (snax_op_result_type; none for a signed type with uint64), each operand
// extended to T by its own signedness; the result wraps at T and is cast to
// the output's type (its low bits, or extended by T's signedness). A fold
// casts each lane from the input's type to the output's, and runs its tree and
// acc at the output's type; its output beat is one word. min and max compare
// by the signedness of the type they run at. Plain C++, no GVSoC types.

#pragma once

#include <cstdint>
#include <string>
#include <vector>


// ElementwiseOp's encodings (snax-forge hw/chisel/.../elementwise/ElementwiseOp.scala)
enum SnaxOp { SNAX_OP_ADD, SNAX_OP_SUB, SNAX_OP_MUL, SNAX_OP_AND, SNAX_OP_OR, SNAX_OP_XOR,
    SNAX_OP_MIN, SNAX_OP_MAX, SNAX_NB_OPS };

static const char *const snax_op_names[SNAX_NB_OPS] =
    {"add", "sub", "mul", "and", "or", "xor", "min", "max"};

// SimdLanes' ops of their own (no ElementwiseOp encoding), after the
// ElementwiseOp ones, as snax-forge's SimdLanes.Axpby, Axpbypcz, Requant,
// Threshold, Iexp, Recip, Qmul and Rqadd: k1 * a + k2 * b;
// (k1 * a + k2 * b + k3 * c) // d; min(max(a // d, lo), hi);
// hi * min(max(a - k + 1, 0), 1); I-BERT's exp of a - b; k // a;
// min(max(a * b // d, lo), hi); min(max(a // d + b, lo), hi)
static const int SNAX_OP_AXPBY = SNAX_NB_OPS;
static const int SNAX_OP_AXPBYPCZ = SNAX_NB_OPS + 1;
static const int SNAX_OP_REQUANT = SNAX_NB_OPS + 2;
static const int SNAX_OP_THRESHOLD = SNAX_NB_OPS + 3;
static const int SNAX_OP_IEXP = SNAX_NB_OPS + 4;
static const int SNAX_OP_RECIP = SNAX_NB_OPS + 5;
static const int SNAX_OP_QMUL = SNAX_NB_OPS + 6;
static const int SNAX_OP_RQADD = SNAX_NB_OPS + 7;
static const int SNAX_NB_NAMED_OPS = 8;
static const char *const snax_op_axpby_name = "axpby";
static const char *const snax_named_ops[SNAX_NB_NAMED_OPS] =
    {"axpby", "axpbypcz", "requant", "threshold", "iexp", "recip", "qmul", "rqadd"};


// An element's type: width 8, 16, 32 or 64 bits, and its signedness. A value
// of a type is held in the low width bits of a uint64_t, zeros above.
struct SnaxType
{
    int width;
    bool is_signed;
};

// NumPy's name of a type: int32, uint8, ...
inline std::string snax_type_name(SnaxType t)
{
    return (t.is_signed ? "int" : "uint") + std::to_string(t.width);
}

inline uint64_t snax_lane_mask(int width)
{
    return width >= 64 ? ~(uint64_t)0 : ((uint64_t)1 << width) - 1;
}


// NumPy's result type of two integer types (np.result_type): the wider of
// two of the same signedness; of a signed and an unsigned one, the signed one
// when it is wider, else signed at twice the unsigned width. False when that
// is past 64 bits (a signed type with uint64: NumPy gives float64), and *t
// is then int64.
inline bool snax_op_result_type(SnaxType a, SnaxType b, SnaxType *t)
{
    if (a.is_signed == b.is_signed)
    {
        *t = {a.width > b.width ? a.width : b.width, a.is_signed};
        return true;
    }
    SnaxType s = a.is_signed ? a : b;
    SnaxType u = a.is_signed ? b : a;
    if (s.width > u.width)
    {
        *t = s;
        return true;
    }
    *t = {2 * u.width > 64 ? 64 : 2 * u.width, true};
    return 2 * u.width <= 64;
}


// A value of type s as type t: sign- or zero-extended by s's signedness when
// t is wider, its low t.width bits when t is narrower (NumPy's astype)
inline uint64_t snax_lane_cast(uint64_t v, SnaxType s, SnaxType t)
{
    v &= snax_lane_mask(s.width);
    if (s.is_signed && s.width < 64 && (v >> (s.width - 1)) & 1)
    {
        v |= ~snax_lane_mask(s.width);
    }
    return v & snax_lane_mask(t.width);
}


// One lane of ElementwiseAlu: a op b at type t, wrapping; min and max
// compare by t's signedness. The operands are cut to t's width first.
inline uint64_t snax_op_compute(int op, SnaxType t, uint64_t a, uint64_t b)
{
    uint64_t mask = snax_lane_mask(t.width);
    a &= mask;
    b &= mask;
    bool a_less = a < b;
    if (t.is_signed)
    {
        // Sign-extend to 64 bits, then compare
        int shift = 64 - t.width;
        a_less = ((int64_t)(a << shift) >> shift) < ((int64_t)(b << shift) >> shift);
    }
    uint64_t r;
    switch (op)
    {
        case SNAX_OP_ADD: r = a + b; break;
        case SNAX_OP_SUB: r = a - b; break;
        case SNAX_OP_MUL: r = a * b; break;
        case SNAX_OP_AND: r = a & b; break;
        case SNAX_OP_OR:  r = a | b; break;
        case SNAX_OP_XOR: r = a ^ b; break;
        case SNAX_OP_MIN: r = a_less ? a : b; break;
        default:       r = a_less ? b : a; break;  // SNAX_OP_MAX
    }
    return r & mask;
}


// A fold's tree (snax-forge's TreeAccumulate): the n lanes of a
// beat, already of type t, reduced to one by op at t, halves first, so for n
// a power of two the pairs of Chisel's reduceTree. One lane gives that lane.
inline uint64_t snax_op_tree(int op, SnaxType t, const uint64_t *lanes, int n)
{
    if (n == 1)
    {
        return lanes[0] & snax_lane_mask(t.width);
    }
    int half = n / 2;
    return snax_op_compute(op, t, snax_op_tree(op, t, lanes, half),
        snax_op_tree(op, t, lanes + half, n - half));
}


// Lane l of a beat of width-bit elements: bits [l * width, (l + 1) * width)
// of its 64-bit channel words side by side, word 0 lowest (the wire slice).
// A width of 8 to 64 divides 64, so a lane never straddles two words.
inline uint64_t snax_lane_get(const uint64_t *words, int width, int lane)
{
    return (words[lane * width / 64] >> (lane * width % 64)) & snax_lane_mask(width);
}

inline void snax_lane_set(uint64_t *words, int width, int lane, uint64_t v)
{
    words[lane * width / 64] |= (v & snax_lane_mask(width)) << (lane * width % 64);
}


// A SimdLanes beat, as NumPy's out = (T(a) op T(b)).astype(out_t): per lane,
// a and b each at its own port's type, both extended to T (the unit's opType,
// which holds both), the op at T, and the result cast to out_t. The words:
// lanes * width / 64 per port (one at fewer lanes than a word), out's cleared
// here.
inline void snax_op_elementwise_at(int op, int lanes, SnaxType a_t, SnaxType b_t,
    SnaxType t, SnaxType out_t, const uint64_t *a, const uint64_t *b, uint64_t *out)
{
    for (int w = 0; w < (lanes * out_t.width + 63) / 64; w++)
    {
        out[w] = 0;
    }
    for (int lane = 0; lane < lanes; lane++)
    {
        uint64_t x = snax_lane_cast(snax_lane_get(a, a_t.width, lane), a_t, t);
        uint64_t y = snax_lane_cast(snax_lane_get(b, b_t.width, lane), b_t, t);
        snax_lane_set(out, out_t.width, lane,
            snax_lane_cast(snax_op_compute(op, t, x, y), t, out_t));
    }
}

// The same at T, a and b's result type (snax_op_result_type, which must give
// one): NumPy's out = (a op b).astype(out_t).
inline void snax_op_elementwise(int op, int lanes, SnaxType a_t, SnaxType b_t,
    SnaxType out_t, const uint64_t *a, const uint64_t *b, uint64_t *out)
{
    SnaxType t;
    snax_op_result_type(a_t, b_t, &t);
    snax_op_elementwise_at(op, lanes, a_t, b_t, t, out_t, a, b, out);
}

// t holds a: their result type is t, so a extends into t without loss
inline bool snax_holds(SnaxType t, SnaxType a)
{
    SnaxType r;
    return snax_op_result_type(t, a, &r) && r.width == t.width && r.is_signed == t.is_signed;
}


// A one-stream SimdLanes beat, as NumPy's out = op(a, k).astype(out_t): per
// lane, a extended to t (its opType, holding a's type), the op at t with the
// constant k, given as its bits (two's complement in 64 bits, a value of t),
// and the result cast to out_t. out's words are cleared here.
inline void snax_op_elementwise_k(int op, int lanes, SnaxType a_t, SnaxType t,
    SnaxType out_t, const uint64_t *a, uint64_t k, uint64_t *out)
{
    for (int w = 0; w < (lanes * out_t.width + 63) / 64; w++)
    {
        out[w] = 0;
    }
    uint64_t y = k & snax_lane_mask(t.width);
    for (int lane = 0; lane < lanes; lane++)
    {
        uint64_t x = snax_lane_cast(snax_lane_get(a, a_t.width, lane), a_t, t);
        snax_lane_set(out, out_t.width, lane,
            snax_lane_cast(snax_op_compute(op, t, x, y), t, out_t));
    }
}


// An axpby SimdLanes beat, as NumPy's out = (k1 * a + k2 * b).astype(out_t)
// (has_k2 false: k1 * a + b): per lane, a and b extended to t (their result
// type, the opType), the products and the sum at t, wrapping, the result cast
// to out_t; k1 and k2 given as their bits (a value of t in 64 bits). out's
// words are cleared here.
inline void snax_op_axpby(int lanes, SnaxType a_t, SnaxType b_t, SnaxType t, SnaxType out_t,
    const uint64_t *a, const uint64_t *b, uint64_t k1, bool has_k2, uint64_t k2, uint64_t *out)
{
    for (int w = 0; w < (lanes * out_t.width + 63) / 64; w++)
    {
        out[w] = 0;
    }
    uint64_t c1 = k1 & snax_lane_mask(t.width);
    uint64_t c2 = k2 & snax_lane_mask(t.width);
    for (int lane = 0; lane < lanes; lane++)
    {
        uint64_t x = snax_lane_cast(snax_lane_get(a, a_t.width, lane), a_t, t);
        uint64_t y = snax_lane_cast(snax_lane_get(b, b_t.width, lane), b_t, t);
        uint64_t scaled = has_k2 ? snax_op_compute(SNAX_OP_MUL, t, c2, y) : y;
        uint64_t r = snax_op_compute(SNAX_OP_ADD, t, snax_op_compute(SNAX_OP_MUL, t, c1, x), scaled);
        snax_lane_set(out, out_t.width, lane, snax_lane_cast(r, t, out_t));
    }
}


// v (a value of t) // 2^shift, NumPy's floor division by a power of two: an
// arithmetic shift at a signed t, a logical one at an unsigned t
inline uint64_t snax_floor_shift(SnaxType t, uint64_t v, int shift)
{
    uint64_t mask = snax_lane_mask(t.width);
    v &= mask;
    if (shift == 0)
    {
        return v;
    }
    if (t.is_signed)
    {
        // NB (D143): NumPy's a // d rounds towards minus infinity, as the arithmetic shift
        int up = 64 - t.width;
        return (uint64_t)(((int64_t)(v << up) >> up) >> shift) & mask;
    }
    return v >> shift;
}


// An axpbypcz SimdLanes beat, as NumPy's
// out = ((k1 * a + k2 * b + k3 * c) // d).astype(out_t): per lane, a, b and c
// extended to t (the opType, holding their types), each term k * x at t (an
// unset k, has_k[i] false: x itself), the sum at t, wrapping, divided by d =
// 2^shift (snax_floor_shift), the result cast to out_t; each k given as its
// bits (a value of t in 64 bits). out's words are cleared here.
inline void snax_op_axpbypcz(int lanes, const SnaxType *in_t, SnaxType t, SnaxType out_t,
    const uint64_t *const *in, const bool *has_k, const uint64_t *k, int shift, uint64_t *out)
{
    for (int w = 0; w < (lanes * out_t.width + 63) / 64; w++)
    {
        out[w] = 0;
    }
    for (int lane = 0; lane < lanes; lane++)
    {
        uint64_t sum = 0;
        for (int i = 0; i < 3; i++)
        {
            uint64_t x = snax_lane_cast(snax_lane_get(in[i], in_t[i].width, lane), in_t[i], t);
            uint64_t term = has_k[i] ? snax_op_compute(SNAX_OP_MUL, t, k[i], x) : x;
            sum = snax_op_compute(SNAX_OP_ADD, t, sum, term);
        }
        snax_lane_set(out, out_t.width, lane,
            snax_lane_cast(snax_floor_shift(t, sum, shift), t, out_t));
    }
}


// A requant SimdLanes beat, as NumPy's
// out = np.minimum(np.maximum(a // d, lo), hi).astype(out_t): per lane, a
// extended to t, divided by d = 2^shift (snax_floor_shift), then max with lo
// and min with hi, in that order, comparing by t's signedness, the result cast
// to out_t; lo and hi given as their bits. out's words are cleared here.
inline void snax_op_requant(int lanes, SnaxType a_t, SnaxType t, SnaxType out_t,
    const uint64_t *a, int shift, uint64_t lo, uint64_t hi, uint64_t *out)
{
    for (int w = 0; w < (lanes * out_t.width + 63) / 64; w++)
    {
        out[w] = 0;
    }
    for (int lane = 0; lane < lanes; lane++)
    {
        uint64_t x = snax_lane_cast(snax_lane_get(a, a_t.width, lane), a_t, t);
        uint64_t q = snax_floor_shift(t, x, shift);
        uint64_t r = snax_op_compute(SNAX_OP_MIN, t, snax_op_compute(SNAX_OP_MAX, t, q, lo), hi);
        snax_lane_set(out, out_t.width, lane, snax_lane_cast(r, t, out_t));
    }
}


// A threshold SimdLanes beat, as NumPy's
// out = (hi * np.minimum(np.maximum(a - k + 1, 0), 1)).astype(out_t): per
// lane, a extended to t, delta = a - k + 1 at t, wrapping; the lane is hi
// where delta is at least 1 by t's signedness, else 0, cast to out_t; k and hi
// given as their bits. out's words are cleared here.
inline void snax_op_threshold(int lanes, SnaxType a_t, SnaxType t, SnaxType out_t,
    const uint64_t *a, uint64_t k, uint64_t hi, uint64_t *out)
{
    for (int w = 0; w < (lanes * out_t.width + 63) / 64; w++)
    {
        out[w] = 0;
    }
    uint64_t mask = snax_lane_mask(t.width);
    uint64_t sign = (uint64_t)1 << (t.width - 1);
    for (int lane = 0; lane < lanes; lane++)
    {
        uint64_t x = snax_lane_cast(snax_lane_get(a, a_t.width, lane), a_t, t);
        // NB (D143): a - k + 1 wraps at t, as NumPy's; a comparison a >= k differs at t's ends
        uint64_t delta = (x - k + 1) & mask;
        bool above = delta != 0 && !(t.is_signed && (delta & sign));
        snax_lane_set(out, out_t.width, lane, snax_lane_cast(above ? hi & mask : 0, t, out_t));
    }
}


// A fold's firing: the beat's lanes, each cast from in_t to out_t, through
// the tree at out_t; the first firing of an output starts its value with
// that, the others fold it in, op(acc, x) at out_t. Returns the output's
// value so far: its one word, the element in the low out_t.width bits.
inline uint64_t snax_op_fold(int op, int lanes, SnaxType in_t, SnaxType out_t,
    const uint64_t *in, bool first, uint64_t acc)
{
    std::vector<uint64_t> x(lanes);
    for (int lane = 0; lane < lanes; lane++)
    {
        x[lane] = snax_lane_cast(snax_lane_get(in, in_t.width, lane), in_t, out_t);
    }
    uint64_t sum = snax_op_tree(op, out_t, x.data(), lanes);
    return first ? sum : snax_op_compute(op, out_t, acc, sum);
}


// The integer of type t with bits v (its low t.width bits), sign-extended to 64 bits
inline int64_t snax_lane_value(SnaxType t, uint64_t v)
{
    int shift = 64 - t.width;
    return t.is_signed ? (int64_t)(v << shift) >> shift : (int64_t)(v & snax_lane_mask(t.width));
}


// The trailing zeros of d's t.width bits: the shift of a divisor d = 2^s read from a CSR,
// t.width - 1 for a d of 0, which no program writes (Chisel's PriorityEncoder)
inline int snax_trailing_zeros(SnaxType t, uint64_t d)
{
    for (int s = 0; s < t.width; s++)
    {
        if ((d >> s) & 1)
        {
            return s;
        }
    }
    return t.width - 1;
}


// An iexp SimdLanes beat, I-BERT's exp of a - b (b a row's max), as NumPy's at t, wrapping:
// g = b - a, z = g // k1 (floor, k1 > 0), p = -g + k1 z + k2 (= k2 - (g mod k1)),
// v = p p + k3, out = v >> z (arithmetic at a signed t), 0 where z >= t's width, v where
// z < 0 (a > b, outside its domain); k1, k2, k3 given as their bits. out's words are cleared.
inline void snax_op_iexp(int lanes, SnaxType a_t, SnaxType b_t, SnaxType t, SnaxType out_t,
    const uint64_t *a, const uint64_t *b, uint64_t k1, uint64_t k2, uint64_t k3, uint64_t *out)
{
    for (int w = 0; w < (lanes * out_t.width + 63) / 64; w++)
    {
        out[w] = 0;
    }
    uint64_t mask = snax_lane_mask(t.width);
    for (int lane = 0; lane < lanes; lane++)
    {
        uint64_t x = snax_lane_cast(snax_lane_get(a, a_t.width, lane), a_t, t);
        uint64_t y = snax_lane_cast(snax_lane_get(b, b_t.width, lane), b_t, t);
        uint64_t g = (y - x) & mask;
        bool big, neg = false;
        uint64_t r, z;
        if (t.is_signed)
        {
            // NB (D143): NumPy's floor division and its remainder in [0, k1); C++'s truncate
            int64_t gv = snax_lane_value(t, g), kv = snax_lane_value(t, k1);
            int64_t q = gv / kv, m = gv % kv;
            if (m < 0)
            {
                q -= 1;
                m += kv;
            }
            z = (uint64_t)q;
            r = (uint64_t)m;
            big = q >= t.width;
            neg = q < 0;
        }
        else
        {
            uint64_t kv = k1 & mask;
            z = g / kv;
            r = g % kv;
            big = z >= (uint64_t)t.width;
        }
        uint64_t p = (k2 - r) & mask;
        uint64_t v = (p * p + k3) & mask;
        uint64_t e = big ? 0 : neg ? v : t.is_signed
            ? (uint64_t)(snax_lane_value(t, v) >> (int)z) & mask : v >> (int)z;
        snax_lane_set(out, out_t.width, lane, snax_lane_cast(e, t, out_t));
    }
}


// A recip SimdLanes beat, k // a as NumPy's at t: floor division (a negative quotient rounds
// down, t's least value over -1 wraps to itself), 0 where a is 0; k given as its bits. out's
// words are cleared here.
inline void snax_op_recip(int lanes, SnaxType a_t, SnaxType t, SnaxType out_t,
    const uint64_t *a, uint64_t k, uint64_t *out)
{
    for (int w = 0; w < (lanes * out_t.width + 63) / 64; w++)
    {
        out[w] = 0;
    }
    uint64_t mask = snax_lane_mask(t.width);
    for (int lane = 0; lane < lanes; lane++)
    {
        uint64_t x = snax_lane_cast(snax_lane_get(a, a_t.width, lane), a_t, t);
        uint64_t q;
        if ((x & mask) == 0)
        {
            q = 0;
        }
        else if (!t.is_signed)
        {
            q = (k & mask) / (x & mask);
        }
        else
        {
            int64_t kv = snax_lane_value(t, k), xv = snax_lane_value(t, x);
            if (xv == -1)
            {
                q = (0 - (uint64_t)kv) & mask;  // -k, wrapping: no overflow in C++
            }
            else
            {
                int64_t v = kv / xv, m = kv % xv;
                q = (uint64_t)(m != 0 && ((m < 0) != (xv < 0)) ? v - 1 : v) & mask;
            }
        }
        snax_lane_set(out, out_t.width, lane, snax_lane_cast(q, t, out_t));
    }
}


// A qmul or rqadd SimdLanes beat, as NumPy's at t, wrapping:
// min(max(a * b // d, lo), hi) (qmul) or min(max(a // d + b, lo), hi) (rqadd), d = 2^shift
// (snax_floor_shift), min and max by t's signedness; lo and hi given as their bits. out's
// words are cleared here.
inline void snax_op_qmul_rqadd(bool qmul, int lanes, SnaxType a_t, SnaxType b_t, SnaxType t,
    SnaxType out_t, const uint64_t *a, const uint64_t *b, int shift, uint64_t lo, uint64_t hi,
    uint64_t *out)
{
    for (int w = 0; w < (lanes * out_t.width + 63) / 64; w++)
    {
        out[w] = 0;
    }
    for (int lane = 0; lane < lanes; lane++)
    {
        uint64_t x = snax_lane_cast(snax_lane_get(a, a_t.width, lane), a_t, t);
        uint64_t y = snax_lane_cast(snax_lane_get(b, b_t.width, lane), b_t, t);
        uint64_t q = qmul ? snax_floor_shift(t, snax_op_compute(SNAX_OP_MUL, t, x, y), shift)
            : snax_op_compute(SNAX_OP_ADD, t, snax_floor_shift(t, x, shift), y);
        uint64_t r = snax_op_compute(SNAX_OP_MIN, t, snax_op_compute(SNAX_OP_MAX, t, q, lo), hi);
        snax_lane_set(out, out_t.width, lane, snax_lane_cast(r, t, out_t));
    }
}
