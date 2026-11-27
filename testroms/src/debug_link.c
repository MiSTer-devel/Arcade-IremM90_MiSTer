// Debug link: a byte stream between the program and a host PC, through a PicoROM's comms session
// (pypicorom start_comms), ported from the PGM testroms. In the simulator, debug_link.* emulates
// the PicoROM (sim/sim_core.cpp, SimCore::DebugLink*).
//
// The PicoROM in the even-byte CPU ROM socket (cpu_l0) keeps the comms registers in a 1K block of
// its own 8-bit ROM image (PicoROM firmware comms.cpp):
//   000 magic "PICO"; 004 active, 008 pending, 00C in_seq, 010 out_seq (32-bit, LSB first)
//   200 in_byte: the host's next byte. Reading it takes the byte: the PicoROM then puts up the
//       next one and increments in_seq, or clears pending once it has none left.
//   300 out_area: the program sends byte b by reading 300h+b; the PicoROM increments out_seq.
// The socket holds the even bytes of the V35's 16-bit ROM, so PicoROM byte r is CPU ROM byte 2r:
// each register byte is the low byte of a CPU word (the V35 is little-endian), and the block is
// 2K of CPU space. The registers are only read, as bytes.

#include <stdint.h>
#include <stdbool.h>

#include "util.h"
#include "debug_link.h"

typedef struct
{
    uint8_t v;      // the PicoROM's byte
    uint8_t odd;    // the odd-byte socket's
} rom_u8;

typedef struct
{
    rom_u8 b[4];    // a PicoROM uint32, LSB first; only b[0] is used
} rom_u32;

typedef volatile struct CommsRegisters
{
    rom_u8 magic[4];
    rom_u32 active;
    rom_u32 pending;
    rom_u32 in_seq;
    rom_u32 out_seq;
    rom_u32 tick_count;
    rom_u32 debug1;
    rom_u32 debug2;
    rom_u8 reserved0[0x100 - 8 * 4];
    rom_u32 tick_reset;
    rom_u8 reserved1[0x100 - 4];
    rom_u32 in_byte;
    rom_u8 reserved2[0x100 - 4];
    rom_u8 out_area[256];
} CommsRegisters;

_Static_assert(sizeof(CommsRegisters) == 0x800, "CommsRegisters size mismatch");

static __far CommsRegisters *const comms_regs =
    (__far CommsRegisters *)((uint32_t)(DEBUG_LINK_DEVICE_ADDR & ~0x3ff) << 13);

static bool magic_valid = false;
static bool comms_active = false;

static uint8_t comms_in_seq;
static uint8_t comms_out_seq;
static volatile uint8_t dummy_read;

static bool comms_check_magic(void)
{
    if (!magic_valid)
    {
        if (comms_regs->magic[0].v == 'P' && comms_regs->magic[1].v == 'I' &&
            comms_regs->magic[2].v == 'C' && comms_regs->magic[3].v == 'O')
        {
            magic_valid = true;
        }
    }

    return magic_valid;
}

bool debug_link_check_active(void)
{
    if (comms_regs->active.b[0].v == 1) return comms_check_magic();
    return false;
}

bool debug_link_update(void)
{
    bool active = debug_link_check_active();

    if (!comms_active && active)
    {
        comms_active = true;
        comms_in_seq = 0;
        comms_out_seq = 0;
    }
    else if (comms_active && !active)
    {
        comms_active = false;
    }

    return active;
}

static char *put_hex2(char *s, uint8_t v)
{
    *s++ = "0123456789ABCDEF"[v >> 4];
    *s++ = "0123456789ABCDEF"[v & 15];
    return s;
}

// "ACT x IN xx/xx OUT xx/xx": the PicoROM's active, in_seq and out_seq, then the program's counts
void debug_link_status(char *str, int len)
{
    char buf[25];
    char *s = buf;
    const char *t;
    for (t = "ACT "; *t; t++) *s++ = *t;
    *s++ = comms_regs->active.b[0].v ? '1' : '0';
    for (t = " IN "; *t; t++) *s++ = *t;
    s = put_hex2(s, comms_regs->in_seq.b[0].v);
    *s++ = '/';
    s = put_hex2(s, comms_in_seq);
    for (t = " OUT "; *t; t++) *s++ = *t;
    s = put_hex2(s, comms_regs->out_seq.b[0].v);
    *s++ = '/';
    s = put_hex2(s, comms_out_seq);
    *s = 0;

    int i;
    for (i = 0; i < len - 1 && buf[i]; i++) str[i] = buf[i];
    if (len > 0) str[i] = 0;
}

// Takes up to maxlen bytes; while the host is still sending (pending), waits for the rest
int debug_link_read(void *buffer, int maxlen)
{
    if (!debug_link_update()) return 0;

    int len = 0;

    uint8_t *buffer8 = (uint8_t *)buffer;

    while (len < maxlen && comms_regs->active.b[0].v &&
           ((comms_in_seq != comms_regs->in_seq.b[0].v) || comms_regs->pending.b[0].v))
    {
        if (comms_in_seq != comms_regs->in_seq.b[0].v)
        {
            buffer8[len] = comms_regs->in_byte.b[0].v;
            comms_in_seq++;
            len++;
        }
    }
    return len;
}

// Sends len bytes, each acknowledged by the PicoROM before the next
int debug_link_write(const void *data, int len)
{
    int sent = 0;

    if (!debug_link_update()) return 0;

    const uint8_t *data8 = (const uint8_t *)data;

    while (sent < len)
    {
        const uint8_t b = data8[sent];
        dummy_read = comms_regs->out_area[b].v;
        comms_out_seq++;
        while (comms_regs->out_seq.b[0].v != comms_out_seq)
        {
            if (!comms_regs->active.b[0].v)
            {
                return sent;
            }
        }
        sent++;
    }

    return sent;
}
