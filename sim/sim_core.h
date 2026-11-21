#ifndef SIM_CORE_H
#define SIM_CORE_H

#include <functional>
#include <memory>
#include <vector>
#include <cstdint>

#include "games.h"
#include "sim_memory.h"

class VerilatedContext;
class M90;
class VerilatedFstC;
class SimSDRAM;
class SimDDR;
class SimVideo;
class SimAudioCapture;

enum class MemoryRegion : int
{
    // SDRAM-backed
    CPU_ROM,
    GFX_ROM,

    // BRAM-backed (verilated model internals)
    WORK_RAM,
    VRAM,
    PALETTE_RAM,
    SOUND_RAM,
    SAMPLE_ROM,

    COUNT
};

enum class TickStopReason
{
    COMPLETED,
    WATCHPOINT_HIT,
    CONDITION_MET,
    TIMEOUT
};

struct TickResult
{
    TickStopReason mReason;
    int mTicksExecuted;

    bool Succeeded() const
    {
        return mReason == TickStopReason::COMPLETED || mReason == TickStopReason::CONDITION_MET;
    }
};

class SimCore
{
  public:
    // Public members that external code needs access to
    M90 *mTop;
    std::unique_ptr<SimVideo> mVideo;
    std::unique_ptr<SimSDRAM> mSDRAM;
    std::unique_ptr<SimDDR> mDDRMemory; // savestate slot window
    std::unique_ptr<SimAudioCapture> mAudioCapture;

    // Simulation state
    uint64_t mTotalTicks;
    bool mSimulationRun;
    bool mSimulationStep;
    int mSimulationStepSize;
    bool mSimulationStepVblank;
    bool mSystemPause;
    bool mSimulationWpSet;
    int mSimulationWpAddr;
    bool mTraceActive;
    char mTraceFilename[64];
    int mTraceDepth;

    // Constructor/Destructor
    SimCore();
    ~SimCore();

    // Main simulation methods
    void SetCommandArgs(int argc, char **argv);
    void Init();
    TickResult Tick(int count = 1);
    TickResult TickUntil(std::function<bool()> until, int limit);
    void Shutdown();
    void SetSignalWatchpointCallback(std::function<bool()> callback);

    // Trace control methods
    void StartTrace(const char *filename, int depth = 1);
    void StopTrace();
    bool IsTraceActive() const
    {
        return mTraceActive;
    }

    // Audio capture control methods
    bool StartAudioCapture(const char *filename, uint64_t simClockHz = 40'000'000ull);
    void StopAudioCapture();
    bool IsAudioCaptureActive() const;

    // IOCTL methods
    bool SendIOCTLData(uint8_t index, const std::vector<uint8_t> &data);

    // Stats
    uint64_t GetTotalTicks() const
    {
        return mTotalTicks;
    }

    void SetGame(Game game);
    Game GetGame() const;
    const char *GetGameName() const;

    // V35 architectural registers, read from the core's public state
    struct CpuRegs
    {
        uint16_t aw, cw, dw, bw, sp, bp, ix, iy;
        uint16_t ds1, ps, ss, ds0, pc, psw;
    };
    CpuRegs GetCpuRegs() const;

    // Linear address of the instruction the V35 last started
    uint32_t GetCpuLinearPc() const;

    MemoryInterface &Memory(MemoryRegion region)
    {
        return *mMemoryRegion[(int)region];
    }

    // Last completed ch3 (CPU) SDRAM transaction, for watchpoints
    uint32_t mLastCpuSdrAddr = 0xffffffff;
    bool mLastCpuSdrRead = false;
    bool mLastCpuSdrValid = false;

  private:
    // Verilator context and top module
    VerilatedContext *mContextp;
    int mArgc;
    char **mArgv;
    std::unique_ptr<VerilatedFstC> mTfp;
    std::function<bool()> mSignalWatchpointCallback;

    std::unique_ptr<MemoryInterface> mMemoryRegion[(int)MemoryRegion::COUNT];

    Game mLoadedGame = GAME_INVALID;

    TickResult TickOneCycle();
    void ServiceSdramChannels();

    // IOCTL helper methods
    void WaitForIOCTLReady();

    void SetMemory(MemoryRegion region, std::unique_ptr<MemoryInterface> &&memory)
    {
        mMemoryRegion[(int)region].swap(memory);
    }
};

// Global instance
extern SimCore gSimCore;

#endif // SIM_CORE_H
