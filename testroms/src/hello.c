#include <stdint.h>
#include <stdbool.h>

#include "util.h"
#include "v35_sfr.h"
#include "playfield.h"
#include "obj.h"

// The SFRs start at FFF00h (IDB = FFh) and are moved to 9FF00h, as the games do
__far V35_SFR *init_sfr = (__far V35_SFR *)0xfff00000;
__far V35_SFR *sfr = (__far V35_SFR *)0x9ff00000;

__far uint16_t *palette_ram = (__far uint16_t *)0xe0000000;

int main()
{
    // The games' setup order: IDB, PMC1 (P17 as READY), WTC, PRC. WTC field 6 (C0000-FFFFF,
    // the GA25 and palette) waits for READY; everything else runs without waits.
    init_sfr->idb = 0x9f;
    sfr->portmc1 = 0x80;
    sfr->wtc = 0x3000;
    sfr->prc = 0x0c; // internal RAM off, CPU clock X1/2

    // Black background, every other colour in palette 0 white
    palette_ram[0] = 0x0000;
    for (int i = 1; i < 16; i++)
        palette_ram[i] = 0x7fff;

    memsetw(VRAM, 0x0000, 0x8000);
    memsetw(OBJRAM, 0x0000, 256);

    pf_enable(0, true);
    pf_enable(1, false);
    pf_set_vram(0, 0x8000);
    pf_set_xy(0, -82, -136);
    pf_set_xy(1, -78, -136);

    pf_text(0, 0, 14, 15, "HELLO WORLD");

    while (true) {}

    return 0;
}
