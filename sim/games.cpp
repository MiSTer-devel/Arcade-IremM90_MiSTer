#include "games.h"
#include "sim_core.h"
#include "file_search.h"
#include "mra_loader.h"
#include "third_party/pugixml.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace
{

struct GameEntry
{
    const char *name;
    const char *mraPath;
};

// clang-format off
const GameEntry gGames[N_GAMES] = {
    /* GAME_DYNABLST */ {"dynablst", "../releases/Bomber Man - Dyna Blaster.mra"},
    /* GAME_ATOMPUNK */ {"atompunk", "../releases/_alternatives/_Bomber Man/Atomic Punk (US).mra"},
    /* GAME_BOMBRMAN */ {"bombrman", "../releases/_alternatives/_Bomber Man/Bomber Man (Japan).mra"},
    /* GAME_BBMANW   */ {"bbmanw",   "../releases/Bomber Man World - New Dyna Blaster - Global Quest.mra"},
    /* GAME_BBMANWJ  */ {"bbmanwj",  "../releases/_alternatives/_Bomber Man World/Bomber Man World (Japan).mra"},
    /* GAME_BBMANWJA */ {"bbmanwja", "../releases/_alternatives/_Bomber Man World/Bomber Man World (Japan, revised sound hardware).mra"},
    /* GAME_NEWAPUNK */ {"newapunk", "../releases/_alternatives/_Bomber Man World/New Atomic Punk - Global Quest (US).mra"},
    /* GAME_RISKCHAL */ {"riskchal", "../releases/Risky Challenge.mra"},
    /* GAME_GUSSUN   */ {"gussun",   "../releases/_alternatives/_Risky Challenge/Gussun Oyoyo (Japan).mra"},
    /* GAME_HASAMU   */ {"hasamu",   "../releases/Hasamu (Japan).mra"},
    /* GAME_DICEGAME */ {"dicegame", "../releases/Dice - The Dice Game!.mra"},
    /* GAME_MATCHIT2 */ {"matchit2", "../releases/Match It II.mra"},
    /* GAME_SHISEN2  */ {"shisen2",  "../releases/_alternatives/_Match It II/Shisensho II.mra"},
    /* GAME_HELLO    */ {"hello",    "../testroms/build/hello/testrom.mra"},
    /* GAME_TIMING   */ {"timing",   "../testroms/build/timing/testrom.mra"},
};
// clang-format on

std::string gLoadedShortName = "none";
uint32_t gDipDefaults = 0x000000;

std::string RomDir()
{
    const char *romDir = std::getenv("M90_ROM_DIR");
    return romDir ? romDir : "../roms";
}

// Parse the <switches default="xx yy zz"> attribute: raw bytes for dip_sw[0],
// dip_sw[1] and dip_sw[2] as MiSTer would send them via ioctl index 254.
uint32_t ParseMraDipDefaults(const char *mraPath)
{
    pugi::xml_document doc;
    if (!doc.load_file(mraPath))
        return 0;

    auto switches = doc.child("misterromdescription").child("switches");
    const char *def = switches.attribute("default").as_string(nullptr);
    if (!def)
        return 0;

    // Separator varies between MRAs: "00,06" or "00 02"
    uint32_t value = 0;
    int shift = 0;
    const char *p = def;
    while (*p && shift < 24)
    {
        char *end;
        unsigned long byte = strtoul(p, &end, 16);
        if (end == p)
            break;
        value |= (uint32_t)(byte & 0xff) << shift;
        shift += 8;
        p = end;
        while (*p == ',' || *p == ' ')
            p++;
    }
    return value;
}

} // namespace

Game GameFind(const char *name)
{
    for (int i = 0; i < N_GAMES; i++)
    {
        if (strcasecmp(gGames[i].name, name) == 0)
            return (Game)i;
    }
    return GAME_INVALID;
}

const char *GameName(Game game)
{
    if (game < N_GAMES)
        return gGames[game].name;
    return "none";
}

const char *GameLoadedShortName()
{
    return gLoadedShortName.c_str();
}

uint32_t GameDipDefaults()
{
    return gDipDefaults;
}

bool GameInitMra(const char *mraPath)
{
    gFileSearch.ClearSearchPaths();
    gFileSearch.AddSearchPath(".");
    gFileSearch.AddSearchPath(RomDir());

    // Add the directory containing the MRA file as a search path
    std::string mraPathStr(mraPath);
    size_t lastSlash = mraPathStr.find_last_of("/\\");
    if (lastSlash != std::string::npos)
    {
        gFileSearch.AddSearchPath(mraPathStr.substr(0, lastSlash));
    }

    MRALoader loader;
    std::vector<uint8_t> romData;
    uint32_t address = 0;

    if (!loader.Load(mraPath, romData, address))
    {
        printf("Failed to load MRA file '%s': %s\n", mraPath, loader.GetLastError().c_str());
        return false;
    }

    // The M90 MRAs load into DDR (address 0x30000000) and the core's
    // ddr_download_adaptor replays the stream into rom_loader; the sim streams
    // it straight into rom_loader instead, so the address is irrelevant here.
    printf("Loaded MRA: %s (%zu bytes, load address %08x)\n", mraPath, romData.size(), address);

    if (!gSimCore.SendIOCTLData(0, romData))
    {
        printf("Failed to send ROM data via ioctl\n");
        return false;
    }

    gDipDefaults = ParseMraDipDefaults(mraPath);

    size_t nameStart = (lastSlash == std::string::npos) ? 0 : lastSlash + 1;
    gLoadedShortName = mraPathStr.substr(nameStart);

    printf("Successfully loaded MRA: %s (dips %06x)\n", mraPath, gDipDefaults);
    return true;
}

bool GameInit(Game game)
{
    if (game >= N_GAMES)
    {
        printf("GameInit: invalid game\n");
        return false;
    }

    const GameEntry &entry = gGames[game];
    if (!GameInitMra(entry.mraPath))
        return false;

    gLoadedShortName = entry.name;
    gSimCore.SetGame(game);
    return true;
}
