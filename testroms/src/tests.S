// Timing test loops. Each runs its operation until the word at `event_ptr` changes (an interrupt
// handler's event count) and returns the number of iterations; an iteration is `reps` copies of
// the operation, then `inc cx; cmp [bx], bp; je`.
//
// Registers in the loop: BX the event pointer, BP the event count's starting value, CX the
// iteration count; the operations use AX, DX, SI, DI and ES.
//
// rom_cache is direct-mapped, 256 lines of 8 bytes on address bits 10-3, so ROM addresses 800h
// apart evict each other.

.code16
// the V35 runs 80186 code; a 386 form (the near Jcc gas picks for a long branch) would run as one of
// NEC's 0Fh instructions
.arch i186

// far: the loop's branch back is a JMP, for a body beyond a short branch's reach
.macro TEST name, setup, op, reps=16, far=0
.section .text.\name, "ax"
.globl \name
\name:
    push %si
    push %di
    push %bp
    push %es
    \setup
    mov event_ptr, %bx
    mov (%bx), %bp
    xor %cx, %cx
    // the loop at a fixed alignment, so its timing doesn't depend on where the linker puts it
    .balign 16, 0x90
1:
    .rept \reps
    \op
    .endr
    inc %cx
    cmp (%bx), %bp
.if \far
    jne 2f
    jmp 1b
2:
.else
    je 1b
.endif
    mov %cx, %ax
    pop %es
    pop %bp
    pop %di
    pop %si
    ret
.endm

// the loop alone
TEST test_loop, "", "", 0
// 16-bit register add, multiply
TEST test_alu, "", "add %ax, %dx"
TEST test_mul, "mov $3, %di", "mul %di"
// work RAM (A0000h)
TEST test_ram_rd, "mov $ram_buf, %si", "mov (%si), %ax"
TEST test_ram_wr, "mov $ram_buf, %si", "mov %ax, (%si)"
// CPU ROM: one cache line (hits), then two lines 800h apart (every read misses)
TEST test_rom_rd, "xor %ax, %ax; mov %ax, %es; mov $0x3000, %si", "mov %es:(%si), %ax"
TEST test_rom_miss, "xor %ax, %ax; mov %ax, %es; mov $0x3000, %si", "mov %es:(%si), %ax; mov %es:0x800(%si), %ax", 8
// a chain of 64 jumps 1024 bytes apart (hops, below): every block's fetch misses
TEST test_code_miss, "", "lcall $0x2000, $0", 1
// palette RAM (E0000h), the last palette's entries, which nothing displays
TEST test_pal_rd, "mov $0xe000, %ax; mov %ax, %es; mov $0x3e0, %si", "mov %es:(%si), %ax"
TEST test_pal_wr, "mov $0xe000, %ax; mov %ax, %es; mov $0x3e0, %si", "mov %ax, %es:(%si)"
// GA25 VRAM (D0000h), the start of the 64K, which the enabled playfield does not use
TEST test_vram_rd, "mov $0xd000, %ax; mov %ax, %es; xor %si, %si", "mov %es:(%si), %ax"
TEST test_vram_wr, "mov $0xd000, %ax; mov %ax, %es; xor %si, %si", "mov %ax, %es:(%si)"

// Linked at 20000h (segment 2000h): far-called at offset 0, returns from the last block
.section .hops, "ax"
.rept 63
    jmp 1f
    .balign 1024
1:
.endr
    lret

// Writes padded with N NOPs (the loop branching back with a JMP, at every N), for the cost of a GA25 write against the time between writes: a
// write that waits for the GA25's next CPU slot costs the same until the padding outlasts the
// slot period. The palette, which has no slots, calibrates the NOPs.
.irp n, 0, 2, 4, 6, 8, 10, 12, 16
TEST test_pal_wr_pad\n, "mov $0xe000, %ax; mov %ax, %es; mov $0x3e0, %si", "mov %ax, %es:(%si); .rept \n; nop; .endr", 16, 1
TEST test_vram_wr_pad\n, "mov $0xd000, %ax; mov %ax, %es; xor %si, %si", "mov %ax, %es:(%si); .rept \n; nop; .endr", 16, 1
.endr

// Write styles, to work RAM (wr_buf, 64 words, no waits): the addressing forms, the operand size,
// the string forms and REP, with string reads and a block move to compare. The string tests set
// DI / SI and count each iteration; `ops` in bin/timing_link.py is the operations per iteration.
#define RAM_ES "push %ds; pop %es; cld; mov $wr_buf, %si"
TEST test_st_mov_b, RAM_ES, "mov %al, (%si)"
TEST test_st_mov_d8, RAM_ES, "mov %ax, 2(%si)"
TEST test_st_mov_acc_dir, RAM_ES, "mov %ax, wr_buf"
TEST test_st_mov_reg_dir, RAM_ES, "mov %dx, wr_buf"
TEST test_st_mov_imm, RAM_ES, "movw $0x1234, (%si)"
TEST test_st_push, RAM_ES, ".rept 16; push %ax; .endr; add $32, %sp", 1
TEST test_st_stosb, RAM_ES, "mov $wr_buf, %di; .rept 16; stosb; .endr", 1
TEST test_st_stosw, RAM_ES, "mov $wr_buf, %di; .rept 16; stosw; .endr", 1
TEST test_st_rep_stosw16, RAM_ES, "push %cx; mov $16, %cx; mov $wr_buf, %di; rep stosw; pop %cx", 1
TEST test_st_rep_stosw64, RAM_ES, "push %cx; mov $64, %cx; mov $wr_buf, %di; rep stosw; pop %cx", 1
TEST test_st_rep_stosb64, RAM_ES, "push %cx; mov $64, %cx; mov $wr_buf, %di; rep stosb; pop %cx", 1
TEST test_st_lodsw, RAM_ES, "mov $wr_buf, %si; .rept 16; lodsw; .endr", 1
TEST test_st_rep_lodsw64, RAM_ES, "push %cx; mov $64, %cx; mov $wr_buf, %si; rep lodsw; pop %cx", 1
TEST test_st_rep_movsw32, RAM_ES, "push %cx; mov $32, %cx; mov $wr_buf, %si; mov $wr_buf+64, %di; rep movsw; pop %cx", 1
