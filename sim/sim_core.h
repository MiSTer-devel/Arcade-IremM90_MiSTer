#ifndef SIM_CORE_H
#define SIM_CORE_H

#include <functional>
#include <deque>
#include <map>
#include <string>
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

    // ROM read check: every datum the V35 latches from a CPU ROM read, compared with the ROM
    // in SDRAM. A mismatch is a stale rom_cache word taken before the cache stalled the CPU.
    struct RomReadCheck
    {
        uint64_t checked = 0;
        uint64_t mismatches = 0;
        uint64_t maxDeferredCe = 0;
        // fewest clk_sys clocks from a ROM read's start (cpu_rom_read rising) to the datum load
        uint64_t minReadAge = ~0ull;
        uint64_t readAge = 0;
        uint64_t firstTick = 0;
        uint32_t firstAddr = 0;
        uint16_t firstGot = 0;
        uint16_t firstExpected = 0;
    };
    RomReadCheck mRomReadCheck;

    // Write statistics: each memory write strobe the V35 puts on the pins, by its WTC field (the
    // 128K block 0-5, 6 for C0000-FFFFF), the M90 region and the lanes (word, the low byte at an
    // even address, the high byte at an odd one); and each I/O write. GA25 cycles: by direction,
    // the CPU clocks READY was low and the instruction (its address and its first bytes, the
    // prefixes and opcode translated in secure mode).
    struct WriteStats
    {
        std::map<std::string, uint64_t> counts;
        std::map<std::string, uint64_t> ga25;
        uint64_t ioWrites = 0;
        uint64_t ticks = 0;
        bool prevMwr = false, prevIowr = false;
        bool inGa25 = false, ga25Write = false;
        uint32_t ga25Halves = 0, ga25Pc = 0;
        // the instruction at the EU's last new bus request (its address when the request rose)
        uint32_t reqPc = 0;
        bool prevReqV = false, prevReqAck = false;
    };
    std::string InstructionBytes(uint32_t linear) const;
    WriteStats mWriteStats;
    void SetSdramLatency(int channel, int fixed, int jitter);

    // Debug link: emulates a PicoROM comms session (pypicorom start_comms) on the PicoROM in the
    // even-byte CPU ROM socket (cpu_l0). deviceAddr is the session's address in that PicoROM, the
    // CPU word address; the registers are patched into the CPU ROM in SDRAM (and in rom_cache)
    // and the V35's ROM reads of in_byte and out_area are the handshake.
    void DebugLinkStart(uint32_t deviceAddr = 0x1F800);
    void DebugLinkStop();
    bool DebugLinkEnabled() const
    {
        return mDebugLinkEnabled;
    }
    // Queues bytes for the program, like the PicoROM's FIFO
    void DebugLinkWrite(const std::vector<uint8_t> &data);
    // Runs the simulation until minBytes have come from the program, or timeoutTicks pass
    std::vector<uint8_t> DebugLinkRead(uint32_t maxBytes, uint32_t minBytes, uint64_t timeoutTicks);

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

    bool mDebugLinkEnabled = false;
    uint32_t mDebugLinkBase = 0;          // CPU ROM byte address of the register block
    uint8_t mDebugLinkInSeq = 0;
    uint8_t mDebugLinkOutSeq = 0;
    bool mDebugLinkPresent = true;        // in_byte is free for the next byte to the program
    std::deque<uint8_t> mDebugLinkTx;     // to the program; the front is in in_byte
    std::deque<uint8_t> mDebugLinkRx;     // from the program
    bool mDebugLinkPrevRead = false;
    uint32_t mDebugLinkPrevAddr = 0;

    TickResult TickOneCycle();
    void CheckRomRead();
    void CountWrite();
    void DebugLinkTick(bool romLoad, uint32_t addr);
    void DebugLinkWriteReg(uint32_t offset, uint8_t value);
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
