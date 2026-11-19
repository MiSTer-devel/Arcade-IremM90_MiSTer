#include "sim_state.h"
#include "M90.h"
#include "sim_ddr.h"
#include "sim_core.h"

#include <dirent.h>
#include <algorithm>
#include <cstring>
#include <sys/stat.h>
#include <sys/types.h>
#include <sstream>
#include <iomanip>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <functional>

namespace
{
uint64_t GetEnvU64(const char *name, uint64_t defaultValue)
{
    const char *value = std::getenv(name);
    if (!value || !*value)
        return defaultValue;

    char *end = nullptr;
    uint64_t parsed = std::strtoull(value, &end, 0);
    return end != value ? parsed : defaultValue;
}

const char *SaveStateStateName(uint8_t state)
{
    switch (state)
    {
    case 0: return "IDLE";
    case 1: return "SAVE_WAIT_PAUSE";
    case 2: return "SAVE_SETTLE";
    case 3: return "SAVE_WAIT_WRITE";
    case 6: return "RESTORE_WAIT_PAUSE";
    case 7: return "RESTORE_WAIT_READ";
    case 8: return "RESTORE_DRAIN";
    default: return "UNKNOWN";
    }
}

// Only the sim_top savestate ports are reported: the M90 core has no
// savestate controller yet.  When it gains one (ssbus/memory_stream, as in the
// M72 core), extend this with its internal state for debugging.
void PrintStateProgress(const char *op, const char *phase, M90 *top, uint64_t elapsedTicks, const char *prefix = "progress")
{
    const uint8_t ssState = top->ss_state_out;

    std::fprintf(stderr,
                 "[sim-state] %s %s: %s elapsed=%" PRIu64 " ss=%s(%u) ddr_busy=%u ddr_read_done=%u\n",
                 op,
                 phase,
                 prefix,
                 elapsedTicks,
                 SaveStateStateName(ssState),
                 ssState,
                 top->ddr_busy,
                 top->ddr_read_complete);
    std::fflush(stderr);
}

bool TickUntilStateCondition(M90 *top, const char *op, const char *phase, const std::function<bool()> &condition)
{
    const uint64_t timeoutTicks = GetEnvU64("M90_STATE_TIMEOUT_TICKS", 20'000'000ull);
    const uint64_t progressTicks = GetEnvU64("M90_STATE_PROGRESS_TICKS", 500'000ull);
    const uint64_t startTicks = gSimCore.GetTotalTicks();
    uint64_t lastProgressTicks = startTicks;
    uint8_t lastSsState = top->ss_state_out;

    PrintStateProgress(op, phase, top, 0, "start");

    while (!condition())
    {
        TickResult tickResult = gSimCore.Tick(1);
        const uint64_t nowTicks = gSimCore.GetTotalTicks();
        const uint64_t elapsedTicks = nowTicks - startTicks;
        const uint8_t ssState = top->ss_state_out;
        const bool changed = ssState != lastSsState;

        if (tickResult.mReason != TickStopReason::COMPLETED)
        {
            PrintStateProgress(op, phase, top, elapsedTicks, "stopped");
            return false;
        }

        if (changed || (nowTicks - lastProgressTicks) >= progressTicks)
        {
            PrintStateProgress(op, phase, top, elapsedTicks);
            lastProgressTicks = nowTicks;
            lastSsState = ssState;
        }

        if (elapsedTicks >= timeoutTicks)
        {
            PrintStateProgress(op, phase, top, elapsedTicks, "timeout");
            return false;
        }
    }

    PrintStateProgress(op, phase, top, gSimCore.GetTotalTicks() - startTicks, "done");
    return true;
}
} // namespace

SimState::SimState(M90 *top, SimDDR *memory, int offset, int size)
    : mTop(top), mMemory(memory), mOffset(offset), mSize(size), mGameName("unknown")
{
}

void SimState::SetGameName(const char *gameName)
{
    mGameName = gameName ? gameName : "";
    EnsureStateDirectory();
}

void SimState::EnsureStateDirectory()
{
    mkdir("states", 0755);
    if (!mGameName.empty())
    {
        std::string gameDir = "states/" + mGameName;
        mkdir(gameDir.c_str(), 0755);
    }
}

std::string SimState::GetStatePath(const char *filename)
{
    if (mGameName.empty())
        return std::string("states/") + filename;
    return "states/" + mGameName + "/" + filename;
}

bool SimState::SaveState(const char *filename)
{
    std::string fullPath = GetStatePath(filename);
    std::fprintf(stderr, "[sim-state] save begin: %s\n", fullPath.c_str());
    std::fflush(stderr);

    mTop->ss_index = 0;
    mTop->ss_do_save = 1;
    if (!TickUntilStateCondition(mTop, "save", "request accepted", [&] { return mTop->ss_state_out != 0; }))
    {
        mTop->ss_do_save = 0;
        return false;
    }

    mTop->ss_do_save = 0;
    if (!TickUntilStateCondition(mTop, "save", "state machine idle", [&] { return mTop->ss_state_out == 0; }))
        return false;

    if (!mMemory->SaveData(fullPath.c_str(), mOffset, mSize))
        return false;

    std::fprintf(stderr, "[sim-state] save complete: %s\n", fullPath.c_str());
    std::fflush(stderr);
    return true;
}

bool SimState::RestoreState(const char *filename)
{
    std::string fullPath = GetStatePath(filename);
    std::fprintf(stderr, "[sim-state] restore begin: %s\n", fullPath.c_str());
    std::fflush(stderr);

    struct stat st;
    if (stat(fullPath.c_str(), &st) == 0)
    {
        std::fprintf(stderr, "[sim-state] restore file size: %lld bytes\n", static_cast<long long>(st.st_size));
        std::fflush(stderr);
    }

    if (!mMemory->LoadData(fullPath.c_str(), mOffset, 1)) // Pass stride=1 explicitly
        return false;

    mTop->ss_index = 0;
    mTop->ss_do_restore = 1;
    if (!TickUntilStateCondition(mTop, "restore", "request accepted", [&] { return mTop->ss_state_out != 0; }))
    {
        mTop->ss_do_restore = 0;
        return false;
    }

    mTop->ss_do_restore = 0;
    if (!TickUntilStateCondition(mTop, "restore", "state machine idle", [&] { return mTop->ss_state_out == 0; }))
        return false;

    // TODO: once the core has savestates, check its restore error/version
    // outputs here (the M72 sim reports the V30 map error and build stamp).

    std::fprintf(stderr, "[sim-state] restore complete: %s\n", fullPath.c_str());
    std::fflush(stderr);
    return true;
}

std::vector<std::string> SimState::GetStateFiles()
{
    std::vector<std::string> files;

    std::string dirPath = mGameName.empty() ? "states" : ("states/" + mGameName);
    DIR *dir = opendir(dirPath.c_str());
    if (!dir)
        return files;

    struct dirent *entry;
    while ((entry = readdir(dir)) != nullptr)
    {
        std::string filename = entry->d_name;
        if (filename.size() > 9 && filename.substr(filename.size() - 9) == ".m90state")
        {
            files.push_back(filename);
        }
    }
    closedir(dir);

    std::sort(files.begin(), files.end());
    return files;
}

std::string SimState::GenerateNextStateName()
{
    std::vector<std::string> existingFiles = GetStateFiles();

    for (int nextNum = 0; nextNum < 1000; nextNum++)
    {
        std::stringstream ss;
        ss << std::setfill('0') << std::setw(3) << nextNum << ".m90state";
        if (std::find(existingFiles.begin(), existingFiles.end(), ss.str()) == existingFiles.end())
        {
            return ss.str();
        }
    }

    return "999.m90state";
}
