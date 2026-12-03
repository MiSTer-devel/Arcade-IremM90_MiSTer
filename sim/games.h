#ifndef GAMES_H
#define GAMES_H 1

#include <stdint.h>

// Directly loadable games (zips expected in ../roms, override with M90_ROM_DIR).
// All are loaded via the MRAs in ../releases.
enum Game : uint8_t
{
    GAME_DYNABLST = 0, // Bomber Man / Dyna Blaster (World)
    GAME_ATOMPUNK,     // Atomic Punk (US)
    GAME_BOMBRMAN,     // Bomber Man (Japan)
    GAME_BBMANW,       // Bomber Man World / New Dyna Blaster - Global Quest
    GAME_BBMANWJ,      // Bomber Man World (Japan)
    GAME_BBMANWJA,     // Bomber Man World (Japan, revised sound hardware)
    GAME_NEWAPUNK,     // New Atomic Punk - Global Quest (US)
    GAME_RISKCHAL,     // Risky Challenge
    GAME_GUSSUN,       // Gussun Oyoyo (Japan)
    GAME_HASAMU,       // Hasamu (Japan)
    GAME_DICEGAME,     // Dice - The Dice Game! (bootleg, unencrypted V35)
    GAME_MATCHIT2,     // Match It II
    GAME_SHISEN2,      // Shisensho II
    GAME_HELLO,        // testroms/ HELLO WORLD (make -C ../testroms)
    GAME_TIMING,       // testroms/ timing test (make -C ../testroms)

    N_GAMES,

    GAME_INVALID = 0xff
};

// SDRAM region base addresses (byte addresses), from rtl/board_pkg.sv LOAD_REGIONS
static const uint32_t CPU_ROM_SDR_BASE = 0x0000000;
static const uint32_t CPU_RAM_SDR_BASE = 0x0100000; // not loaded
static const uint32_t SAMPLE_ROM_SDR_BASE = 0x0200000;
static const uint32_t GFX_ROM_SDR_BASE = 0x0400000; // stored 64-bit reordered

// rom_loader stream region indices (order of LOAD_REGIONS in rtl/board_pkg.sv)
enum RomRegion : uint8_t
{
    REGION_CPU_ROM = 0,
    REGION_GFX,
    REGION_SOUND_CPU,
    REGION_SOUND_SAMPLES,
    REGION_CRYPT,
};

Game GameFind(const char *name);
const char *GameName(Game game);
const char *GameLoadedShortName();

bool GameInit(Game game);
bool GameInitMra(const char *mraPath);

// DIP switch defaults for the loaded game ({dip_sw[2], dip_sw[1], dip_sw[0]},
// raw MRA bytes as presented to sim_top's dipswitch port)
uint32_t GameDipDefaults();

#endif // GAMES_H
