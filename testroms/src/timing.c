// M90 timing test: counts how much the CPU gets done between video events, for comparing the
// core against the real board. The time base is the vertical blank (INTP0, high in vblank): its
// start and end are interrupts, and the V35's TM0 counts CPU clocks / 6 throughout, so every
// window is also measured in timer ticks. TM1 is started at each vblank end with half the active
// period, and its interrupt schedules work in the middle of the display (it also turns the
// background blue from there to the next vblank, a visible check of the timer on screen).
//
// The tests take one frame each, back to back, then the results are shown; they are also kept at
// A0000h (struct results) for the simulator to read, and are served over the debug link between
// passes (bin/timing_link.py).

#include <stdint.h>
#include <stdbool.h>

#include "util.h"
#include "v35_sfr.h"
#include "playfield.h"
#include "obj.h"
#include "debug_link.h"

#define __fint() asm volatile(".byte 0x0f, 0x92")

// The SFRs start at FFF00h (IDB = FFh) and are moved to 9FF00h, as the games do
static __far V35_SFR *const init_sfr = (__far V35_SFR *)0xfff00000;
static __far V35_SFR *const sfr = (__far V35_SFR *)0x9ff00000;

static __far uint16_t *const palette_ram = (__far uint16_t *)0xe0000000;

#define INTM_ES0 0x04       // INTP0 on its rising edge (vblank start) when set, else falling
#define TMC_START 0x80      // TS: interval mode, CPU clock / 6
#define IC_ENABLE 0x07      // interrupt control: unmasked, vectored, priority 7
#define IC_DISABLE 0x47

#ifndef WTC_VALUE
#define WTC_VALUE 0x3000    // READY waits for C0000-FFFFF, none elsewhere
#endif

#define COLOR_BLACK 0x0000
#define COLOR_MARKER 0x5000 // dark blue: the background after TM1's interrupt

struct results
{
    uint16_t magic;         // 'TM' once the first pass is done
    uint16_t pass;
    // TM0 ticks (CPU clock / 6)
    uint16_t frame_ticks;   // vblank start to vblank start
    uint16_t vblank_ticks;  // vblank start to vblank end
    uint16_t tm1_delay;     // TM1's period (MD1 + 1), set to half the active period
    uint16_t tm1_ticks;     // vblank end to TM1's interrupt
    // loop iterations in a frame (16 operations each, see tests.S)
    uint16_t loop, alu, mul, ram_rd, ram_wr, rom_rd, rom_miss, code_miss;
    // loop iterations in the vblank, then in the active display, of the same frame
    uint16_t pal_rd_vbl, pal_rd_act, pal_wr_vbl, pal_wr_act;
    uint16_t vram_rd_vbl, vram_rd_act, vram_wr_vbl, vram_wr_act;
    // GA25 writes from TM1's interrupt to the next vblank
    uint16_t timed_vram_wr;
    // loop iterations in a frame of writes padded with 0, 2, 4, 6, 8, 10, 12, 16 NOPs (PAD_NOPS)
    uint16_t pal_wr_pad[8], vram_wr_pad[8];
    // loop iterations in a frame of each write style (STYLE_TESTS)
    uint16_t style[14];
};

__attribute__((section(".results"))) volatile struct results results;

// event counts, advanced by the interrupt handlers; tests.S loops until *event_ptr changes
volatile uint16_t vbl_start_count, vbl_end_count, tm1_count;
volatile uint16_t *event_ptr;
uint16_t ram_buf[16];
uint16_t wr_buf[64];    // the write style tests' buffer

static uint16_t tm0_vbl_start, tm0_vbl_end;
static volatile uint16_t tm1_delay = 0x1000;

uint16_t test_loop(void), test_alu(void), test_mul(void), test_ram_rd(void), test_ram_wr(void),
    test_rom_rd(void), test_rom_miss(void), test_code_miss(void), test_pal_rd(void),
    test_pal_wr(void), test_vram_rd(void), test_vram_wr(void);

#define PAD_TESTS(name) \
    uint16_t name##0(void), name##2(void), name##4(void), name##6(void), name##8(void), \
        name##10(void), name##12(void), name##16(void); \
    static uint16_t (*const name##s[8])(void) = {name##0, name##2, name##4, name##6, name##8, \
        name##10, name##12, name##16};
PAD_TESTS(test_pal_wr_pad)
PAD_TESTS(test_vram_wr_pad)

uint16_t test_st_mov_b(void), test_st_mov_d8(void), test_st_mov_acc_dir(void),
    test_st_mov_reg_dir(void), test_st_mov_imm(void), test_st_push(void), test_st_stosb(void),
    test_st_stosw(void), test_st_rep_stosw16(void), test_st_rep_stosw64(void),
    test_st_rep_stosb64(void), test_st_lodsw(void), test_st_rep_lodsw64(void),
    test_st_rep_movsw32(void);
// in the order of bin/timing_link.py's STYLES
static uint16_t (*const style_tests[14])(void) = {
    test_st_mov_b, test_st_mov_d8, test_st_mov_acc_dir, test_st_mov_reg_dir, test_st_mov_imm,
    test_st_push, test_st_stosb, test_st_stosw, test_st_rep_stosw16, test_st_rep_stosw64,
    test_st_rep_stosb64, test_st_lodsw, test_st_rep_lodsw64, test_st_rep_movsw32,
};

__attribute__((interrupt)) void __far intp0_handler()
{
    uint16_t t = sfr->tm0;
    if (sfr->intm & INTM_ES0)
    {
        // vblank start: TM0 counts down
        sfr->intm &= ~INTM_ES0;
        results.frame_ticks = tm0_vbl_start - t;
        tm0_vbl_start = t;
        palette_ram[0] = COLOR_BLACK;
        vbl_start_count++;
    }
    else
    {
        // vblank end: start TM1 for the middle of the display
        sfr->intm |= INTM_ES0;
        results.vblank_ticks = tm0_vbl_start - t;
        tm0_vbl_end = t;
        results.tm1_delay = tm1_delay;
        sfr->md1 = tm1_delay - 1;
        sfr->tmc1 = TMC_START;
        vbl_end_count++;
    }
    __fint();
}

__attribute__((interrupt)) void __far tm1_handler()
{
    sfr->tmc1 = 0;
    results.tm1_ticks = tm0_vbl_end - sfr->tm0;
    palette_ram[0] = COLOR_MARKER;
    tm1_count++;
    __fint();
}

__attribute__((interrupt)) void __far unused_handler()
{
    __fint();
}

// The V35's vectors: INTP0 is 24, TM1 29
__attribute__((section(".vectors"))) __attribute__((used))
static const __far void *vectors[32] = {
    [0 ... 31] = unused_handler,
    [24] = intp0_handler,
    [29] = tm1_handler,
};

static void wait_event(volatile uint16_t *event)
{
    uint16_t v = *event;
    while (*event == v) {}
}

// The tests run back to back: each returns just after a vblank start, where the next begins.

// One frame, from vblank start to vblank start
static uint16_t frame(uint16_t (*test)(void))
{
    event_ptr = &vbl_start_count;
    return test();
}

// From vblank start to vblank end, then to the next vblank start
static void windows(uint16_t (*test)(void), volatile uint16_t *vbl, volatile uint16_t *act)
{
    event_ptr = &vbl_end_count;
    *vbl = test();
    event_ptr = &vbl_start_count;
    *act = test();
}

// Debug link requests, served between passes:
//   request  'T' 'M' version seq cmd len, then len bytes of payload
//   response 't' 'm' version seq status len, then len bytes of payload
// Values are little-endian (the V35's order).
#define LINK_VERSION 1
#define LINK_PING_MAGIC 0x9035

enum
{
    LINK_CMD_PING = 0x01,        // -> u16 LINK_PING_MAGIC, u16 pass
    LINK_CMD_GET_RESULTS = 0x10, // -> struct results, from the last complete pass
    LINK_CMD_READ_MEM = 0x20,    // u16 offset, u16 segment, u8 count -> count bytes
};

enum
{
    LINK_OK = 0x00,
    LINK_BAD_VERSION = 0x02,
    LINK_BAD_LENGTH = 0x03,
    LINK_BAD_CMD = 0x04,
};

static void link_reply(uint8_t seq, uint8_t status, const void *payload, uint8_t len)
{
    const uint8_t hdr[6] = {'t', 'm', LINK_VERSION, seq, status, len};
    debug_link_write(hdr, sizeof(hdr));
    if (len) debug_link_write(payload, len);
}

// The host sends a whole request at once, so a short one is dropped
static bool link_read_exact(uint8_t *buf, int len)
{
    int got = 0, n;
    while (got < len && (n = debug_link_read(buf + got, len - got)) > 0)
        got += n;
    return got == len;
}

static void serve_link(void)
{
    uint8_t req[6 + 255];
    uint8_t rsp[255];

    while (debug_link_read(req, 1) == 1)
    {
        if (req[0] != 'T' || !link_read_exact(req + 1, 1) || req[1] != 'M') continue;
        if (!link_read_exact(req + 2, 4)) return;
        const uint8_t version = req[2], seq = req[3], cmd = req[4], len = req[5];
        if (!link_read_exact(req + 6, len)) return;
        const uint8_t *payload = req + 6;

        if (version != LINK_VERSION)
        {
            link_reply(seq, LINK_BAD_VERSION, 0, 0);
            continue;
        }

        switch (cmd)
        {
        case LINK_CMD_PING:
        {
            const uint16_t ping[2] = {LINK_PING_MAGIC, results.pass};
            link_reply(seq, LINK_OK, ping, sizeof(ping));
            break;
        }
        case LINK_CMD_GET_RESULTS:
            link_reply(seq, LINK_OK, (const void *)&results, sizeof(results));
            break;
        case LINK_CMD_READ_MEM:
        {
            if (len != 5)
            {
                link_reply(seq, LINK_BAD_LENGTH, 0, 0);
                break;
            }
            const uint32_t addr = (uint32_t)(payload[2] | payload[3] << 8) << 16 | (payload[0] | payload[1] << 8);
            const __far uint8_t *src = (const __far uint8_t *)addr;
            const uint8_t count = payload[4];
            for (int i = 0; i < count; i++) rsp[i] = src[i];
            link_reply(seq, LINK_OK, rsp, count);
            break;
        }
        default:
            link_reply(seq, LINK_BAD_CMD, 0, 0);
            break;
        }
    }
}

static void hex4(char *s, uint16_t v)
{
    for (int i = 3; i >= 0; i--)
    {
        s[i] = "0123456789ABCDEF"[v & 15];
        v >>= 4;
    }
}

// Writes `fmt` at (x, y), each '#' run of four replaced by the next value
static void show(uint16_t x, uint16_t y, const char *fmt, const volatile uint16_t *vals)
{
    char line[44];
    int i = 0;
    for (; *fmt && i < 40; fmt++)
    {
        if (*fmt == '#')
        {
            hex4(line + i, *vals++);
            i += 4;
        }
        else
        {
            line[i++] = *fmt;
        }
    }
    line[i] = 0;
    pf_text(0, 0, x, y, line);
}

static void display(void)
{
    const volatile struct results *r = &results;
    show(1, 1, "M90 TIMING TEST           PASS #", &r->pass);
    show(1, 3, "TM0 TICKS  FRAME #  VBLANK #", &r->frame_ticks);
    show(1, 4, "TM1 DELAY  SET   #  TOOK   #", &r->tm1_delay);
    show(1, 6, "ITERATIONS PER FRAME", 0);
    show(1, 7, "LOOP   #  ALU    #  MUL    #", &r->loop);
    show(1, 8, "RAM RD #  RAM WR #", &r->ram_rd);
    show(1, 9, "ROM RD #  MISS   #  CODE   #", &r->rom_rd);
    show(1, 11, "            VBLANK  ACTIVE", 0);
    show(1, 12, "PAL RD       #    #", &r->pal_rd_vbl);
    show(1, 13, "PAL WR       #    #", &r->pal_wr_vbl);
    show(1, 14, "VRAM RD      #    #", &r->vram_rd_vbl);
    show(1, 15, "VRAM WR      #    #", &r->vram_wr_vbl);
    show(1, 17, "VRAM WR AFTER TM1  #", &r->timed_vram_wr);
}

int main()
{
    // The games' setup order: IDB, PMC1 (P17 as READY), WTC, PRC. WTC field 6 (C0000-FFFFF,
    // the GA25 and palette) waits for READY; everything else runs without waits.
    init_sfr->idb = 0x9f;
    sfr->portmc1 = 0x80;
    sfr->wtc = WTC_VALUE;
    sfr->prc = 0x0c; // internal RAM off, CPU clock X1/2
#ifdef RFM_VALUE
    sfr->rfm = RFM_VALUE; // the games leave it at its reset value, FCh: refresh on
#endif

    palette_ram[0] = COLOR_BLACK;
    for (int i = 1; i < 16; i++)
        palette_ram[i] = 0x7fff;

    memsetw(VRAM, 0x0000, 0x8000);
    memsetw(OBJRAM, 0x0000, 256);

    pf_enable(0, true);
    pf_enable(1, false);
    pf_set_vram(0, 0x8000);
    pf_set_xy(0, -82, -136);
    pf_set_xy(1, -78, -136);

    // TM0 free-running (MD0 FFFFh), TM1 started at each vblank end
    sfr->md0 = 0xffff;
    sfr->tmc0 = TMC_START;
    sfr->tmic0 = IC_DISABLE;
    sfr->tmic1 = IC_ENABLE;
    sfr->tmic2 = IC_DISABLE;
    sfr->exic1 = IC_DISABLE;
    sfr->exic2 = IC_DISABLE;
    sfr->intm = INTM_ES0;
    sfr->exic0 = IC_ENABLE;
    asm volatile("sti");

    while (true)
    {
        wait_event(&vbl_start_count);
        results.loop = frame(test_loop);
        results.alu = frame(test_alu);
        results.mul = frame(test_mul);
        results.ram_rd = frame(test_ram_rd);
        results.ram_wr = frame(test_ram_wr);
        results.rom_rd = frame(test_rom_rd);
        results.rom_miss = frame(test_rom_miss);
        results.code_miss = frame(test_code_miss);
        windows(test_pal_rd, &results.pal_rd_vbl, &results.pal_rd_act);
        windows(test_pal_wr, &results.pal_wr_vbl, &results.pal_wr_act);
        windows(test_vram_rd, &results.vram_rd_vbl, &results.vram_rd_act);
        windows(test_vram_wr, &results.vram_wr_vbl, &results.vram_wr_act);

        // GA25 writes from TM1's interrupt to the vblank
        wait_event(&tm1_count);
        event_ptr = &vbl_start_count;
        results.timed_vram_wr = test_vram_wr();

        for (int i = 0; i < 8; i++)
        {
            results.pal_wr_pad[i] = frame(test_pal_wr_pads[i]);
            results.vram_wr_pad[i] = frame(test_vram_wr_pads[i]);
        }

        for (int i = 0; i < 14; i++)
            results.style[i] = frame(style_tests[i]);

        // half the active period, for the next frames
        tm1_delay = (results.frame_ticks - results.vblank_ticks) / 2;

        results.pass++;
        results.magic = 0x4d54;
        display();
        serve_link();
    }

    return 0;
}
