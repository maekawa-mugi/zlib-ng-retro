/* inflate_fast_asm.h -- dual-issue scheduled R5900 inflate loop.
 * For conditions of distribution and use, see copyright notice in zlib.h
 *
 * See inflate_fast_mmi.c for the context layout, exit codes and the C handling
 * of the rare cases.
 *
 * Bit buffer. IN is the address of the last 64-bit load and BITS the number of
 * bits consumed since then. The hold registers keep the unread bits shifted
 * LEFT BY TWO, so that "hold & (mask << 2)" is directly a byte offset into the
 * 4-byte code tables. The two low bits hold stale data and are always masked.
 *  - DSRLV only looks at the low six bits of the count, so a whole table entry
 *    (code length in its low byte) can be used as the shift count.
 *  - BITS accumulates whole entries too: only its low byte is meaningful (the
 *    sum never exceeds 64) and it is cleaned when the buffer is refilled.
 *
 * Budget between two refills: at most 7 bits left over from byte alignment, two
 * literals (30) and a length with extra bits (20) = 57. With 32 or more bits
 * consumed the buffer is reloaded before the distance (at most 28 bits).
 *
 * The first iteration after entry may still use bits that belong to a previous
 * input buffer, so bytes before next_in must never be loaded: it runs with a
 * zero LAST, and .Lzib_done validates IN before the loop proper is entered.
 *
 * Schedule: pairs follow the R5900 rules (one load/store per cycle, load
 * results usable two cycles later); the comments mark the issue cycles.
 *
 * $1=dist mask<<2 $4=beg $5=4 $8=entry $16=IN $17=LAST $18=OUT $19=END
 * $20/$11=hold $21=BITS $22=lcode $23=dcode $30=len mask<<2 $14=len $15=dist */
int zng_inflate_burst(void *ctx);

/* One literal: decode entry $8 from hold X, leaving the new hold in Y and the
 * next entry in $8. Five issue cycles; branches to NONLIT for anything else. */
#define ZIB_LITERAL(X, Y, NONLIT) \
    "andi   $10, $8, 0xff00\n\t" \
    "dsrlv  " Y ", " X ", $8\n\t" \
    "bnez   $10, " NONLIT "\n\t" \
    "and    $12, " Y ", $30\n\t" \
    "addu   $12, $12, $22\n\t" \
    "addu   $21, $21, $8\n\t" \
    "srl    $24, $8, 16\n\t" \
    "lw     $8, 0($12)\n\t" \
    "sb     $24, 0($18)\n\t" \
    "addiu  $18, $18, 1\n\t"

/* Anything but a literal. X is the hold before and Y after consuming $8. */
#define ZIB_NONLITERAL(X, Y, N) \
    ".Lzib_nonlit" N ":\n\t" \
    "and    $12, " Y ", $1\n\t"          /* distance table lookup */ \
    "andi   $2, $10, 0x1000\n\t" \
    "addu   $12, $12, $23\n\t" \
    "dsllv  $13, $5, $8\n\t" \
    "beqz   $2, .Lzib_notlen" N "\n\t" \
    "lw     $9, 0($12)\n\t" \
    "daddiu $13, $13, -1\n\t"            /* length extra bits */ \
    "srl    $2, $8, 8\n\t" \
    "and    $13, $13, " X "\n\t" \
    "addiu  $2, $2, -14\n\t" \
    "dsrlv  $13, $13, $2\n\t" \
    "srl    $14, $8, 16\n\t" \
    "addu   $21, $21, $8\n\t" \
    "addu   $14, $14, $13\n\t" \
    "andi   $2, $21, 0x60\n\t"           /* 32 or more bits used? */ \
    "dsllv  $13, $5, $9\n\t" \
    "bnez   $2, .Lzib_refill" N "\n\t" \
    "daddiu $13, $13, -1\n" \
    ".Lzib_dist" N ":\n\t" \
    "and    $13, $13, " Y "\n\t"         /* distance extra bits */ \
    "andi   $2, $9, 0x1000\n\t" \
    "beqz   $2, .Lzib_notdist" N "\n\t" \
    "srl    $3, $9, 8\n\t" \
    "addiu  $3, $3, -14\n\t" \
    "srl    $15, $9, 16\n\t" \
    "dsrlv  $13, $13, $3\n\t" \
    "addu   $21, $21, $9\n\t" \
    "addu   $15, $15, $13\n\t" \
    "srl    $3, $21, 3\n\t" \
    "subu   $2, $18, $15\n\t"            /* match source */ \
    "andi   $3, $3, 31\n\t" \
    "sltu   $6, $2, $4\n\t" \
    "sltiu  $7, $14, 17\n\t" \
    "bnez   $6, .Lzib_window" N "\n\t" \
    "sltiu  $6, $15, 8\n\t" \
    "b      .Lzib_copy\n\t" \
    "sltu   $6, $6, $7\n" \
    /* cold: reload the hold before the distance code */ \
    ".Lzib_refill" N ":\n\t" \
    "srl    $3, $21, 3\n\t" \
    "andi   $21, $21, 7\n\t" \
    "andi   $3, $3, 31\n\t" \
    "addu   $16, $16, $3\n\t" \
    "ldr    " Y ", 0($16)\n\t" \
    "ldl    " Y ", 7($16)\n\t" \
    "dsrlv  " Y ", " Y ", $21\n\t" \
    "b      .Lzib_dist" N "\n\t" \
    "dsll   " Y ", " Y ", 2\n" \
    /* cold: second-level distance table, or invalid code */ \
    ".Lzib_notdist" N ":\n\t" \
    "andi   $2, $9, 0x4000\n\t" \
    "addu   $21, $21, $9\n\t" \
    "dsrlv  " Y ", " Y ", $9\n\t" \
    "bnez   $2, .Lzib_exit" N "\n\t" \
    "li     $7, 3\n\t" \
    "andi   $3, $3, 15\n\t" \
    "dsllv  $2, $5, $3\n\t" \
    "addiu  $2, $2, -4\n\t" \
    "and    $2, $2, " Y "\n\t" \
    "srl    $12, $9, 16\n\t" \
    "sll    $12, $12, 2\n\t" \
    "addu   $2, $2, $12\n\t" \
    "addu   $2, $2, $23\n\t" \
    "lw     $9, 0($2)\n\t" \
    "dsllv  $13, $5, $9\n\t" \
    "b      .Lzib_dist" N "\n\t" \
    "daddiu $13, $13, -1\n" \
    /* cold: second-level literal/length table, end of block, invalid code */ \
    ".Lzib_notlen" N ":\n\t" \
    "andi   $2, $10, 0x4000\n\t" \
    "addu   $21, $21, $8\n\t" \
    "bnez   $2, .Lzib_endcode" N "\n\t" \
    "srl    $3, $8, 8\n\t" \
    "andi   $3, $3, 15\n\t" \
    "dsllv  $2, $5, $3\n\t" \
    "addiu  $2, $2, -4\n\t" \
    "and    $2, $2, " Y "\n\t" \
    "srl    $12, $8, 16\n\t" \
    "sll    $12, $12, 2\n\t" \
    "addu   $2, $2, $12\n\t" \
    "addu   $2, $2, $22\n\t" \
    "lw     $8, 0($2)\n\t" \
    "b      .Lzib_last\n\t" \
    "move   $20, " Y "\n" \
    /* cold: the match starts before this call's output */ \
    ".Lzib_window" N ":\n\t" \
    "dsrlv  " Y ", " Y ", $9\n\t" \
    "lw     $3, 88($29)\n\t" \
    "li     $7, 4\n\t" \
    "sw     $14, 52($3)\n\t" \
    "sw     $15, 56($3)\n" \
    "b      .Lzib_exit" N "\n\t" \
    "nop\n" \
    ".Lzib_endcode" N ":\n\t" \
    "andi   $2, $10, 0x2000\n\t"        /* set: end of block (1), clear: invalid (2) */ \
    "li     $7, 2\n\t" \
    "li     $3, 1\n\t" \
    "movn   $7, $3, $2\n" \
    ".Lzib_exit" N ":\n\t" \
    "b      .Lzib_leave\n\t" \
    "move   $20, " Y "\n"

__asm__(
    ".text\n"
    ".align 4\n"
    ".globl zng_inflate_burst\n"
    ".hidden zng_inflate_burst\n"
    ".type  zng_inflate_burst, @function\n"
    ".set push\n"
    ".set noreorder\n"
    ".set noat\n"
    "zng_inflate_burst:\n"
    "addiu  $29, $29, -96\n\t"
    "sd     $31, 0($29)\n\t"
    "sd     $16, 8($29)\n\t"
    "sd     $17, 16($29)\n\t"
    "sd     $18, 24($29)\n\t"
    "sd     $19, 32($29)\n\t"
    "sd     $20, 40($29)\n\t"
    "sd     $21, 48($29)\n\t"
    "sd     $22, 56($29)\n\t"
    "sd     $23, 64($29)\n\t"
    "sd     $30, 72($29)\n\t"
    "sw     $4, 88($29)\n\t"
    "lw     $16, 0($4)\n\t"
    "lw     $18, 8($4)\n\t"
    "lw     $19, 12($4)\n\t"
    "ld     $20, 24($4)\n\t"
    "lw     $21, 32($4)\n\t"
    "lw     $22, 36($4)\n\t"
    "lw     $23, 40($4)\n\t"
    "lw     $30, 44($4)\n\t"
    "lw     $1, 48($4)\n\t"
    "lw     $4, 16($4)\n\t"
    "li     $5, 4\n\t"
    "sll    $30, $30, 2\n\t"
    "sll    $1, $1, 2\n"
    /* $16=next_in $20=pending bits $21=their count */
    ".Lzib_merge:\n\t"
    "ldr    $3, 0($16)\n\t"
    "ldl    $3, 7($16)\n\t"
    "addiu  $2, $21, 7\n\t"
    "srl    $2, $2, 3\n\t"
    "dsllv  $3, $3, $21\n\t"
    "or     $20, $20, $3\n\t"
    "subu   $16, $16, $2\n\t"
    "sll    $2, $2, 3\n\t"
    "subu   $21, $2, $21\n\t"
    "dsll   $20, $20, 2\n\t"
    "move   $17, $0\n\t"
    "sltu   $3, $18, $19\n\t"
    "and    $12, $20, $30\n\t"
    "addu   $12, $12, $22\n\t"
    "beqz   $3, .Lzib_leave0\n\t"
    "lw     $8, 0($12)\n\t"
    "nop\n\t"
    "b      .Lzib_loop\n\t"
    "nop\n\t"
    ".align 3\n"

    ".Lzib_loop2:\n\t"
    "dsll   $20, $20, 2\n"
    ".Lzib_loop:\n\t"
    ZIB_LITERAL("$20", "$11", ".Lzib_nonlit1")
    ZIB_LITERAL("$11", "$20", ".Lzib_nonlit2")
    ".Lzib_last:\n\t"
    ZIB_LITERAL("$20", "$11", ".Lzib_nonlit1")
    /* The next entry is already on its way: it needs 9 or 10 bits, and at
     * least 12 are left. Refill the hold behind that load. */
    "srl    $3, $21, 3\n\t"
    "andi   $21, $21, 7\n\t"
    "andi   $3, $3, 31\n\t"
    "sltu   $7, $18, $19\n\t"
    "addu   $16, $16, $3\n\t"
    "ldr    $20, 0($16)\n\t"
    "sltu   $6, $16, $17\n\t"
    "ldl    $20, 7($16)\n\t"
    "and    $6, $6, $7\n\t"
    "bnez   $6, .Lzib_loop2\n\t"
    "dsrlv  $20, $20, $21\n\t"
    "b      .Lzib_done\n\t"
    "dsll   $20, $20, 2\n\t"

    ".align 3\n"
    ZIB_NONLITERAL("$20", "$11", "1")
    ".align 3\n"
    ZIB_NONLITERAL("$11", "$20", "2")

    /* Match copy. $2=source $3=bytes consumed $6=(len <= 16 && dist >= 8).
     * The refill and the next table lookup run inside the copy's latencies. */
    ".align 3\n"
    ".Lzib_copy:\n\t"
    "addu   $16, $16, $3\n\t"
    "andi   $21, $21, 7\n\t"
    "beqz   $6, .Lzib_call\n\t"
    "ldr    $7, 0($2)\n\t"
    "ldl    $7, 7($2)\n\t"
    "addu   $24, $18, $14\n\t"
    "ldr    $20, 0($16)\n\t"
    "sltu   $6, $16, $17\n\t"
    "ldl    $20, 7($16)\n\t"
    "sltu   $25, $24, $19\n\t"
    "sdr    $7, 0($18)\n\t"
    "and    $6, $6, $25\n\t"
    "sdl    $7, 7($18)\n\t"
    "dsrlv  $20, $20, $21\n\t"
    "ldr    $7, 8($2)\n\t"
    "dsll   $20, $20, 2\n\t"
    "ldl    $7, 15($2)\n\t"
    "and    $12, $20, $30\n\t"
    "addu   $12, $12, $22\n\t"
    "lw     $8, 0($12)\n\t"
    "sdr    $7, 8($18)\n\t"
    "sdl    $7, 15($18)\n\t"
    "bnez   $6, .Lzib_loop\n\t"
    "move   $18, $24\n\t"

    ".Lzib_done:\n\t"
    "lw     $4, 88($29)\n\t"
    "bnez   $17, .Lzib_leave0\n\t"       /* real budget exhausted */
    "lw     $3, 0($4)\n\t"               /* next_in at entry */
    "lw     $17, 4($4)\n\t"
    "sltu   $2, $16, $3\n\t"
    "bnez   $2, .Lzib_remerge\n\t"
    "addiu  $17, $17, -8\n\t"
    "lw     $4, 16($4)\n\t"
    /* First iteration done, IN is inside the buffer: reload and go on. */
    "ldr    $20, 0($16)\n\t"
    "ldl    $20, 7($16)\n\t"
    "sltu   $6, $16, $17\n\t"
    "sltu   $7, $18, $19\n\t"
    "dsrlv  $20, $20, $21\n\t"
    "dsll   $20, $20, 2\n\t"
    "and    $6, $6, $7\n\t"
    "and    $12, $20, $30\n\t"
    "addu   $12, $12, $22\n\t"
    "bnez   $6, .Lzib_loop\n\t"
    "lw     $8, 0($12)\n\t"
    "b      .Lzib_leave\n\t"
    "li     $7, 0\n"
    /* Fewer bits used than were pending at entry: keep the unread ones. */
    ".Lzib_remerge:\n\t"
    "subu   $2, $3, $16\n\t"
    "sll    $2, $2, 3\n\t"
    "subu   $21, $2, $21\n\t"            /* bits still pending */
    "lw     $2, 32($4)\n\t"
    "ld     $20, 24($4)\n\t"
    "move   $16, $3\n\t"
    "lw     $4, 16($4)\n\t"
    "subu   $2, $2, $21\n\t"
    "b      .Lzib_merge\n\t"
    "dsrlv  $20, $20, $2\n"

    ".Lzib_call:\n\t"
    "move   $4, $18\n\t"
    "move   $5, $2\n\t"
    "move   $6, $14\n\t"
    "jal    chunkmemset_safe_mmi_fast\n\t"
    "move   $7, $14\n\t"
    "ldr    $20, 0($16)\n\t"
    "move   $18, $2\n\t"
    "ldl    $20, 7($16)\n\t"
    "li     $5, 4\n\t"
    "lw     $4, 88($29)\n\t"
    "sltu   $7, $18, $19\n\t"
    "dsrlv  $20, $20, $21\n\t"
    "lw     $1, 48($4)\n\t"
    "dsll   $20, $20, 2\n\t"
    "lw     $4, 16($4)\n\t"
    "and    $12, $20, $30\n\t"
    "sltu   $6, $16, $17\n\t"
    "addu   $12, $12, $22\n\t"
    "and    $6, $6, $7\n\t"
    "sll    $1, $1, 2\n\t"
    "bnez   $6, .Lzib_loop\n\t"
    "lw     $8, 0($12)\n\t"
    "b      .Lzib_done\n\t"
    "nop\n"

    ".Lzib_leave0:\n\t"
    "li     $7, 0\n"
    /* $7 = exit code */
    ".Lzib_leave:\n\t"
    "lw     $4, 88($29)\n\t"
    "dsrl   $20, $20, 2\n\t"
    "addiu  $2, $16, 8\n\t"
    "andi   $21, $21, 0xff\n\t"
    "sw     $2, 0($4)\n\t"
    "li     $2, 64\n\t"
    "subu   $2, $2, $21\n\t"
    "sw     $18, 8($4)\n\t"
    "sd     $20, 24($4)\n\t"
    "sw     $2, 32($4)\n\t"
    "move   $2, $7\n\t"
    "ld     $31, 0($29)\n\t"
    "ld     $16, 8($29)\n\t"
    "ld     $17, 16($29)\n\t"
    "ld     $18, 24($29)\n\t"
    "ld     $19, 32($29)\n\t"
    "ld     $20, 40($29)\n\t"
    "ld     $21, 48($29)\n\t"
    "ld     $22, 56($29)\n\t"
    "ld     $23, 64($29)\n\t"
    "ld     $30, 72($29)\n\t"
    "jr     $31\n\t"
    "addiu  $29, $29, 96\n\t"
    ".set pop\n\t"
    ".size zng_inflate_burst, .-zng_inflate_burst\n"
);
