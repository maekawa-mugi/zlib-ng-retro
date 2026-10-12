/* inflate_fast_mmi.c -- inflate_fast() for the R5900.
 * For conditions of distribution and use, see copyright notice in zlib.h
 *
 * Two interchangeable implementations of inflate_fast_mmi():
 *
 *  - default (MIPS_MMI_INFLATE_FAST): the generic fast-decode template
 *    instantiated with chunk primitives built on chunkmemset_safe_mmi_fast()
 *    (exact LZ77 copy semantics, QFSRV/LQ/SQ for long matches, overlapped
 *    stores for short ones). Only the fast variant; "safe" stays generic.
 *
 *  - MIPS_MMI_INFLATE_FAST_ASM: the whole symbol loop in hand-scheduled
 *    assembly (inflate_fast_asm.h), with the rare cases handled here in C.
 */
#ifdef MIPS_MMI

#include "zbuild.h"
#include "arch_functions.h"

#if defined(MIPS_MMI_INFLATE_FAST) && !defined(MIPS_MMI_INFLATE_FAST_ASM)

#define CHUNKSIZE  chunksize_mmi
static inline size_t chunksize_mmi(void) { return 8; }

/* The template may overwrite past out+len (up to 258 bytes of slack are
 * guaranteed); the exact copy below never does, which is always allowed. */
static inline uint8_t *chunkcopy_mmi(uint8_t *out, uint8_t const *from, size_t len) {
    return chunkmemset_safe_mmi_fast(out, (uint8_t *)from, len, len);
}
static inline uint8_t *chunkmemset_mmi(uint8_t *out, uint8_t *from, size_t len) {
    return chunkmemset_safe_mmi_fast(out, from, len, len);
}
/* Distances below the chunk size are handled inside the copy itself. */
static inline uint8_t *chunkunroll_mmi(uint8_t *out, unsigned *dist, unsigned *len) {
    (void)dist; (void)len;
    return out;
}
#define CHUNKCOPY    chunkcopy_mmi
#define CHUNKMEMSET  chunkmemset_mmi
#define CHUNKUNROLL  chunkunroll_mmi

static inline uint8_t *CHUNKCOPY_SAFE(uint8_t *out, uint8_t *from, size_t len, uint8_t *safe) {
    if (out == from)
        return out + len;
    const size_t safelen = (size_t)(safe - out);
    return chunkmemset_safe_mmi_fast(out, from, len, safelen);
}

#define INFLATE_FAST inflate_fast_mmi
#include "inffast_tpl.h"

#endif /* template instance */

#if defined(MIPS_MMI_INFLATE_FAST_ASM) && \
    !defined(INFLATE_STRICT) && !defined(INFLATE_ALLOW_INVALID_DISTANCE_TOOFAR_ARRR)

#include "zutil.h"
#include "inftrees.h"
#include "inflate.h"
#include "inflate_p.h"
#include "functable.h"

#include "inflate_fast_asm.h"

/* Exit codes of zng_inflate_burst():
 *   0 loop finished (input or output budget used up)
 *   1 end of block        2 invalid literal/length code
 *   3 invalid distance code
 *   4 a match reaching back before this call's output (len/dist in ctx). */
typedef struct {
    uint32_t in, last, out, end, beg, pad0;
    uint64_t hold;
    uint32_t bits, lcode, dcode, lmask, dmask, len, dist, pad1;
} burst_ctx;

/* Give back whole unread bytes, but never beyond the start of this call's
 * input: up to 32 bits may already be pending on entry (inflatePrime), and the
 * bytes they came from are not in front of next_in. */
static inline void burst_return_unused(burst_ctx *c, z_const unsigned char *next_in) {
    const uint32_t taken = c->in - (uint32_t)(uintptr_t)next_in;
    uint32_t unused = c->bits >> 3;
    if (unused > taken)
        unused = taken;
    c->in -= unused;
    c->bits -= unused << 3;
    c->hold &= (UINT64_C(1) << c->bits) - 1;
}

#ifdef MIPS_MMI_INFLATE_SPR
/* Decode from tables in the 16 KiB scratchpad RAM so that they neither miss in
 * nor evict the 8 KiB data cache. Opt-in, for programs that can hand over the
 * scratchpad: ENOUGH * sizeof(code) bytes from MIPS_MMI_INFLATE_SPR_BASE are overwritten
 * by every inflate() call.
 *
 * The tables in inflate_state (or the constant fixed ones) stay authoritative.
 * They are copied at each entry and nothing is expected to survive the return,
 * so streams may be interleaved and the application may use the scratchpad
 * between calls. It must not be touched while inflate() runs, that is by an
 * interrupt handler, by DMA or by another thread that can preempt this one. */
#ifndef MIPS_MMI_INFLATE_SPR_BASE
#  define MIPS_MMI_INFLATE_SPR_BASE 0x70000000u
#endif
/* Input or output space below which the copy costs more than it saves. */
#ifndef MIPS_MMI_INFLATE_SPR_MIN
#  define MIPS_MMI_INFLATE_SPR_MIN 1024
#endif

static void spr_load_tables(const struct inflate_state *state, burst_ctx *c) {
    code *spr = (code *)(uintptr_t)MIPS_MMI_INFLATE_SPR_BASE;
    size_t dist_at;

    if (state->lencode == state->codes) {
        /* Dynamic block: both tables are consecutive, "next" is their end. */
        dist_at = (size_t)(state->distcode - state->codes);
        zng_mmi_memcpy(spr, state->codes, (size_t)(state->next - state->codes) * sizeof(code));
    } else {
        /* Fixed block: complete codes without second-level tables. */
        dist_at = (size_t)1 << state->lenbits;
        zng_mmi_memcpy(spr, state->lencode, dist_at * sizeof(code));
        zng_mmi_memcpy(spr + dist_at, state->distcode, sizeof(code) << state->distbits);
    }
    c->lcode = (uint32_t)(uintptr_t)spr;
    c->dcode = (uint32_t)(uintptr_t)(spr + dist_at);
}
#endif

void Z_INTERNAL inflate_fast_mmi(PREFIX3(stream) *strm, uint32_t start) {
    struct inflate_state *state = (struct inflate_state *)strm->state;
    burst_ctx c;
    unsigned char *beg, *safe, *window;
    unsigned wsize, whave, wnext;
    z_const unsigned char *last;

    c.in = (uint32_t)(uintptr_t)strm->next_in;
    last = strm->next_in + (strm->avail_in - (INFLATE_FAST_MIN_HAVE - 1));
    c.last = (uint32_t)(uintptr_t)last;
    c.out = (uint32_t)(uintptr_t)strm->next_out;
    beg = strm->next_out - (start - strm->avail_out);
    c.beg = (uint32_t)(uintptr_t)beg;
    safe = strm->next_out + strm->avail_out;
    c.end = (uint32_t)(uintptr_t)(safe - INFLATE_FAST_MIN_LEFT + 1);
    wsize = state->wsize;
    whave = state->whave;
    wnext = state->wnext;
    window = state->window;
    (void)wsize;
    c.hold = state->hold;
    c.bits = state->bits;
    c.lcode = (uint32_t)(uintptr_t)state->lencode;
    c.dcode = (uint32_t)(uintptr_t)state->distcode;
#ifdef MIPS_MMI_INFLATE_SPR
    if (strm->avail_in >= MIPS_MMI_INFLATE_SPR_MIN && strm->avail_out >= MIPS_MMI_INFLATE_SPR_MIN)
        spr_load_tables(state, &c);
#endif
    c.lmask = (1U << state->lenbits) - 1;
    c.dmask = (1U << state->distbits) - 1;

    for (;;) {
        const int why = zng_inflate_burst(&c);
        if (why == 0)
            break;
        if (why == 1) {
            state->mode = TYPE;
            break;
        }
        if (why == 2) {
            SET_BAD("invalid literal/length code");
            break;
        }
        if (why == 3) {
            SET_BAD("invalid distance code");
            break;
        }
        /* why == 4: the match starts in the sliding window. */
        unsigned char *out = (unsigned char *)(uintptr_t)c.out;
        unsigned len = c.len, dist = c.dist;
        unsigned op = (unsigned)(out - beg);        /* max distance in output */
        op = dist - op;                              /* distance back in window */
        if (op > whave) {
            c.out = (uint32_t)(uintptr_t)out;
            SET_BAD("invalid distance too far back");
            break;
        }
        unsigned char *from = window;
        if (wnext == 0) {                            /* very common case */
            from += wsize - op;
        } else if (wnext >= op) {                    /* contiguous in window */
            from += wnext - op;
        } else {                                     /* wrap around window */
            op -= wnext;
            from += wsize - op;
            if (op < len) {                          /* some from end of window */
                len -= op;
                out = chunkmemset_safe_mmi_fast(out, from, op, (size_t)(safe - out));
                from = window;                       /* more from start of window */
                op = wnext;
            }
        }
        if (op < len) {                              /* still need some from output */
            len -= op;
            out = chunkmemset_safe_mmi_fast(out, from, op, (size_t)(safe - out));
            out = chunkmemset_safe_mmi_fast(out, out - dist, len, (size_t)(safe - out));
        } else {
            out = chunkmemset_safe_mmi_fast(out, from, len, (size_t)(safe - out));
        }
        c.out = (uint32_t)(uintptr_t)out;
        burst_return_unused(&c, strm->next_in);
        if (!(c.in < c.last && c.out < c.end))
            break;
    }

    burst_return_unused(&c, strm->next_in);
    unsigned char *in = (unsigned char *)(uintptr_t)c.in;
    unsigned char *out = (unsigned char *)(uintptr_t)c.out;

    strm->next_in = in;
    strm->next_out = out;
    strm->avail_in = (unsigned)(in < last ? (INFLATE_FAST_MIN_HAVE - 1) + (last - in)
                                          : (INFLATE_FAST_MIN_HAVE - 1) - (in - last));
    strm->avail_out = (unsigned)(safe - out);
    state->hold = (uint32_t)c.hold;
    state->bits = c.bits;
}

#endif /* asm instance */
#endif /* MIPS_MMI */
