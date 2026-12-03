#include "sim_controller.h"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <set>
#include <sstream>

#include "file_search.h"
#include "games.h"
#include "imgui_wrap.h"
#include "sim_hierarchy.h"
#include "sim_state.h"
#include "sim_video.h"

#include "M90.h"
#include "M90___024root.h"
#include "M90__Syms.h"
#include "verilated.h"

#include "vltstd/vpi_user.h"

namespace
{

constexpr const char *kSavestatesUnsupported =
    "savestates are not supported by the M90 core yet (rebuild with SAVESTATES=1 once they are)";

// GA25 visible area (MAME m90: 320x240)
constexpr int kVideoWidth = 320;
constexpr int kVideoHeight = 240;

const char *RunStopReasonToString(RunStopReason reason)
{
    switch (reason)
    {
    case RunStopReason::COMPLETED:
        return "completed";
    case RunStopReason::CONDITION_MET:
        return "condition_met";
    case RunStopReason::WATCHPOINT_HIT:
        return "watchpoint_hit";
    case RunStopReason::TIMEOUT:
        return "timeout";
    case RunStopReason::ERROR:
        return "error";
    }
    return "error";
}

const char *VpiTypeToKind(PLI_INT32 type)
{
    switch (type)
    {
    case vpiModule:
        return "module";
    case vpiReg:
        return "reg";
    case vpiNet:
        return "net";
    case vpiMemoryWord:
        return "memory_word";
    default:
        return "signal";
    }
}

void CollectVpiSignalsRecursive(vpiHandle moduleHandle, std::vector<SignalInfo> &signals, std::set<std::string> &seen)
{
    if (moduleHandle == nullptr)
        return;

    if (vpiHandle regIter = vpi_iterate(vpiReg, moduleHandle))
    {
        while (vpiHandle regHandle = vpi_scan(regIter))
        {
            const char *fullName = vpi_get_str(vpiFullName, regHandle);
            if (fullName == nullptr)
                continue;

            std::string name = fullName;
            if (!seen.insert(name).second)
                continue;

            SignalInfo info;
            info.mName = name;
            info.mWidth = std::max(0, vpi_get(vpiSize, regHandle));
            info.mKind = VpiTypeToKind(vpi_get(vpiType, regHandle));
            info.mSource = "vpi";
            signals.push_back(std::move(info));
        }
    }

    if (vpiHandle moduleIter = vpi_iterate(vpiModule, moduleHandle))
    {
        while (vpiHandle childModule = vpi_scan(moduleIter))
        {
            CollectVpiSignalsRecursive(childModule, signals, seen);
        }
    }
}
} // namespace

SimController gSimController;

ControllerResult<EmptyResult> SimController::EnsureInitialized() const
{
    if (!mInitialized)
    {
        return ControllerResult<EmptyResult>::Failure("not_initialized", "Simulator is not initialized");
    }
    return ControllerResult<EmptyResult>::Success({});
}

ControllerResult<EmptyResult> SimController::Initialize(bool headless)
{
    if (mInitialized)
    {
        return ControllerResult<EmptyResult>::Success({});
    }

    mHeadless = headless;

    gSimCore.Init();
    gFileSearch.AddSearchPath(".");

    // Savestate DDR slot window (reserved: the core has no savestate support
    // yet; the base mirrors the M72 core's SS_DDR_BASE)
    constexpr int kStateOffset = 0x3E000000;
    constexpr int kStateSize = 1 * 1024 * 1024;
    mStateManager = new SimState(gSimCore.mTop, gSimCore.mDDRMemory.get(), kStateOffset, kStateSize);

    if (mHeadless)
    {
        gSimCore.mVideo->Init(kVideoWidth, kVideoHeight, nullptr);
    }
    else
    {
        gSimCore.mVideo->Init(kVideoWidth, kVideoHeight, ImguiGetRenderer());
    }

    Verilated::traceEverOn(true);
    gSimCore.mTop->dipswitch = mDipSwitch;

    mInitialized = true;
    return ControllerResult<EmptyResult>::Success({});
}

ControllerResult<EmptyResult> SimController::Shutdown()
{
    if (mStateManager)
    {
        delete mStateManager;
        mStateManager = nullptr;
    }

    if (mInitialized)
    {
        gSimCore.Shutdown();
    }

    mInitialized = false;
    mVpiHandleCache.clear();
    return ControllerResult<EmptyResult>::Success({});
}

ControllerResult<EmptyResult> SimController::LoadGame(const std::string &name)
{
    auto initResult = EnsureInitialized();
    if (!initResult.ok)
        return initResult;

    Game game = GameFind(name.c_str());
    if (game == GAME_INVALID)
    {
        return ControllerResult<EmptyResult>::Failure("unknown_game", "Unknown game: " + name);
    }

    if (!GameInit(game))
    {
        return ControllerResult<EmptyResult>::Failure("load_failed", "Failed to load game: " + name);
    }

    mStateManager->SetGameName(GameLoadedShortName());
    mDipSwitch = GameDipDefaults();
    gSimCore.mTop->dipswitch = mDipSwitch;
    return ControllerResult<EmptyResult>::Success({});
}

ControllerResult<EmptyResult> SimController::LoadMra(const std::string &path)
{
    auto initResult = EnsureInitialized();
    if (!initResult.ok)
        return initResult;

    if (!GameInitMra(path.c_str()))
    {
        return ControllerResult<EmptyResult>::Failure("load_failed", "Failed to load MRA: " + path);
    }

    mStateManager->SetGameName(gSimCore.GetGameName());
    mDipSwitch = GameDipDefaults();
    gSimCore.mTop->dipswitch = mDipSwitch;
    return ControllerResult<EmptyResult>::Success({});
}

ControllerResult<EmptyResult> SimController::Reset(uint64_t cycles)
{
    auto initResult = EnsureInitialized();
    if (!initResult.ok)
        return initResult;

    gSimCore.mTop->reset = 1;
    gSimCore.Tick(cycles);
    gSimCore.mTop->reset = 0;
    return ControllerResult<EmptyResult>::Success({});
}

ControllerResult<RunResult> SimController::RunCycles(uint64_t cycles)
{
    auto initResult = EnsureInitialized();
    if (!initResult.ok)
    {
        return ControllerResult<RunResult>::Failure(initResult.errorCode, initResult.errorMessage);
    }

    ApplyInputState();
    TickResult tickResult = gSimCore.Tick(static_cast<int>(cycles));
    RunResult runResult;
    runResult.mReason = ConvertTickStopReason(tickResult.mReason);
    runResult.mTicksExecuted = tickResult.mTicksExecuted;
    return ControllerResult<RunResult>::Success(runResult);
}

ControllerResult<RunResult> SimController::RunFrames(uint64_t frames)
{
    auto initResult = EnsureInitialized();
    if (!initResult.ok)
    {
        return ControllerResult<RunResult>::Failure(initResult.errorCode, initResult.errorMessage);
    }

    RunResult runResult;
    for (uint64_t i = 0; i < frames; i++)
    {
        ApplyInputState();
        TickResult lowResult = gSimCore.TickUntil([&] { return gSimCore.mTop->vblank == 0; }, 10000000);
        runResult.mTicksExecuted += lowResult.mTicksExecuted;
        if (!lowResult.Succeeded())
        {
            runResult.mReason = ConvertTickStopReason(lowResult.mReason);
            return ControllerResult<RunResult>::Success(runResult);
        }

        TickResult highResult = gSimCore.TickUntil([&] { return gSimCore.mTop->vblank != 0; }, 10000000);
        runResult.mTicksExecuted += highResult.mTicksExecuted;
        if (!highResult.Succeeded())
        {
            runResult.mReason = ConvertTickStopReason(highResult.mReason);
            return ControllerResult<RunResult>::Success(runResult);
        }

        runResult.mFramesExecuted++;
    }

    runResult.mReason = RunStopReason::COMPLETED;
    return ControllerResult<RunResult>::Success(runResult);
}

ControllerResult<RunResult> SimController::RunUntil(const RunUntilRequest &request)
{
    auto initResult = EnsureInitialized();
    if (!initResult.ok)
    {
        return ControllerResult<RunResult>::Failure(initResult.errorCode, initResult.errorMessage);
    }

    if (EvaluateCondition(request.mCondition))
    {
        RunResult result;
        result.mReason = RunStopReason::CONDITION_MET;
        return ControllerResult<RunResult>::Success(result);
    }

    uint64_t ticks = 0;
    while (true)
    {
        if (request.mTimeoutCycles > 0 && ticks >= request.mTimeoutCycles)
        {
            RunResult result;
            result.mReason = RunStopReason::TIMEOUT;
            result.mTicksExecuted = ticks;
            return ControllerResult<RunResult>::Success(result);
        }

        ApplyInputState();
        TickResult tickResult = gSimCore.Tick(1);
        ticks += tickResult.mTicksExecuted;
        if (tickResult.mReason != TickStopReason::COMPLETED)
        {
            RunResult result;
            result.mReason = ConvertTickStopReason(tickResult.mReason);
            result.mTicksExecuted = ticks;
            return ControllerResult<RunResult>::Success(result);
        }

        if (EvaluateCondition(request.mCondition))
        {
            RunResult result;
            result.mReason = RunStopReason::CONDITION_MET;
            result.mTicksExecuted = ticks;
            return ControllerResult<RunResult>::Success(result);
        }
    }
}

ControllerResult<SimStatus> SimController::GetStatus() const
{
    SimStatus status;
    status.mInitialized = mInitialized;
    status.mRunning = gSimCore.mSimulationRun;
    status.mPaused = gSimCore.mSystemPause;
    status.mTraceActive = gSimCore.IsTraceActive();
    status.mHeadless = mHeadless;
    status.mTotalTicks = gSimCore.GetTotalTicks();
    status.mGameName = mInitialized ? gSimCore.GetGameName() : "";
    return ControllerResult<SimStatus>::Success(status);
}

ControllerResult<EmptyResult> SimController::SetSdramLatency(const std::string &channel, uint64_t fixed,
                                                            uint64_t jitter)
{
    auto initResult = EnsureInitialized();
    if (!initResult.ok)
        return initResult;
    int ch;
    if (channel == "cpu")
        ch = 2;
    else if (channel == "gfx")
        ch = 0;
    else if (channel == "sample")
        ch = 1;
    else
        return ControllerResult<EmptyResult>::Failure("bad_request",
                                                      "channel must be \"cpu\", \"gfx\" or \"sample\"");
    gSimCore.SetSdramLatency(ch, (int)fixed, (int)jitter);
    return ControllerResult<EmptyResult>::Success({});
}

ControllerResult<EmptyResult> SimController::DebugLinkStart(uint32_t deviceAddr)
{
    auto initResult = EnsureInitialized();
    if (!initResult.ok)
        return initResult;
    gSimCore.DebugLinkStart(deviceAddr);
    return ControllerResult<EmptyResult>::Success({});
}

ControllerResult<EmptyResult> SimController::DebugLinkStop()
{
    auto initResult = EnsureInitialized();
    if (!initResult.ok)
        return initResult;
    gSimCore.DebugLinkStop();
    return ControllerResult<EmptyResult>::Success({});
}

ControllerResult<EmptyResult> SimController::DebugLinkWrite(const std::vector<uint8_t> &data)
{
    auto initResult = EnsureInitialized();
    if (!initResult.ok)
        return initResult;
    gSimCore.DebugLinkWrite(data);
    return ControllerResult<EmptyResult>::Success({});
}

ControllerResult<DebugLinkReadResult> SimController::DebugLinkRead(uint32_t maxBytes, uint32_t minBytes,
                                                                  uint64_t timeoutTicks)
{
    auto initResult = EnsureInitialized();
    if (!initResult.ok)
        return ControllerResult<DebugLinkReadResult>::Failure(initResult.errorCode, initResult.errorMessage);
    DebugLinkReadResult result;
    result.mData = gSimCore.DebugLinkRead(maxBytes, minBytes, timeoutTicks);
    return ControllerResult<DebugLinkReadResult>::Success(result);
}

ControllerResult<RomReadCheckResult> SimController::GetRomReadCheck(bool reset)
{
    auto initResult = EnsureInitialized();
    if (!initResult.ok)
        return ControllerResult<RomReadCheckResult>::Failure(initResult.errorCode, initResult.errorMessage);
    const SimCore::RomReadCheck &c = gSimCore.mRomReadCheck;
    RomReadCheckResult r;
    r.mChecked = c.checked;
    r.mMismatches = c.mismatches;
    r.mMaxDeferredCe = c.maxDeferredCe;
    r.mMinReadAge = c.minReadAge;
    r.mFirstTick = c.firstTick;
    r.mFirstAddr = c.firstAddr;
    r.mFirstGot = c.firstGot;
    r.mFirstExpected = c.firstExpected;
    if (reset)
        gSimCore.mRomReadCheck = {};
    return ControllerResult<RomReadCheckResult>::Success(r);
}

ControllerResult<WriteStatsResult> SimController::GetWriteStats(bool reset)
{
    auto initResult = EnsureInitialized();
    if (!initResult.ok)
        return ControllerResult<WriteStatsResult>::Failure(initResult.errorCode, initResult.errorMessage);
    const SimCore::WriteStats &w = gSimCore.mWriteStats;
    WriteStatsResult r;
    r.mCounts = w.counts;
    r.mGa25 = w.ga25;
    r.mIoWrites = w.ioWrites;
    r.mTicks = w.ticks;
    if (reset)
    {
        gSimCore.mWriteStats.counts.clear();
        gSimCore.mWriteStats.ga25.clear();
        gSimCore.mWriteStats.ioWrites = 0;
        gSimCore.mWriteStats.ticks = 0;
    }
    return ControllerResult<WriteStatsResult>::Success(r);
}

ControllerResult<CpuState> SimController::GetCpuState() const
{
    auto initResult = EnsureInitialized();
    if (!initResult.ok)
    {
        return ControllerResult<CpuState>::Failure(initResult.errorCode, initResult.errorMessage);
    }

    CpuState state;
    state.mPc = gSimCore.GetCpuLinearPc();
    // V35 registers (SimCore::GetCpuRegs), reported in NEC order
    // AW,CW,DW,BW,SP,BP,IX,IY,DS1,PS,SS,DS0,PC,PSW (the x86 equivalents
    // AX,CX,DX,BX,SP,BP,SI,DI,ES,CS,SS,DS,IP,FLAGS). PC is the offset of the
    // instruction the core last started.
    const SimCore::CpuRegs v35 = gSimCore.GetCpuRegs();
    for (uint16_t reg : {v35.aw, v35.cw, v35.dw, v35.bw, v35.sp, v35.bp, v35.ix,
                         v35.iy, v35.ds1, v35.ps, v35.ss, v35.ds0, v35.pc, v35.psw})
        state.mRegisters.push_back(reg);
    return ControllerResult<CpuState>::Success(state);
}

ControllerResult<MemoryRegion> SimController::ParseRegion(const std::string &name) const
{
    static const std::vector<std::pair<std::string, MemoryRegion>> kRegions = {
        {"CPU_ROM", MemoryRegion::CPU_ROM},
        {"GFX_ROM", MemoryRegion::GFX_ROM},
        {"WORK_RAM", MemoryRegion::WORK_RAM},
        {"VRAM", MemoryRegion::VRAM},
        {"PALETTE_RAM", MemoryRegion::PALETTE_RAM},
        {"SOUND_RAM", MemoryRegion::SOUND_RAM},
        {"SAMPLE_ROM", MemoryRegion::SAMPLE_ROM},
    };

    for (const auto &entry : kRegions)
    {
        if (entry.first == name)
        {
            return ControllerResult<MemoryRegion>::Success(entry.second);
        }
    }

    return ControllerResult<MemoryRegion>::Failure("invalid_region", "Unknown memory region: " + name);
}

ControllerResult<MemoryReadResult> SimController::ReadMemory(const std::string &region, uint32_t address, uint32_t size) const
{
    auto initResult = EnsureInitialized();
    if (!initResult.ok)
    {
        return ControllerResult<MemoryReadResult>::Failure(initResult.errorCode, initResult.errorMessage);
    }

    auto regionResult = ParseRegion(region);
    if (!regionResult.ok)
    {
        return ControllerResult<MemoryReadResult>::Failure(regionResult.errorCode, regionResult.errorMessage);
    }

    MemoryReadResult result;
    result.mRegion = region;
    result.mAddress = address;
    result.mData.resize(size);
    gSimCore.Memory(regionResult.value).Read(address, size, result.mData.data());
    return ControllerResult<MemoryReadResult>::Success(result);
}

ControllerResult<EmptyResult> SimController::WriteMemory(const std::string &region, uint32_t address, const std::vector<uint8_t> &data)
{
    auto initResult = EnsureInitialized();
    if (!initResult.ok)
        return initResult;

    auto regionResult = ParseRegion(region);
    if (!regionResult.ok)
    {
        return ControllerResult<EmptyResult>::Failure(regionResult.errorCode, regionResult.errorMessage);
    }

    gSimCore.Memory(regionResult.value).Write(address, static_cast<uint32_t>(data.size()), data.data());
    return ControllerResult<EmptyResult>::Success({});
}

ControllerResult<std::vector<std::string>> SimController::ListRegions() const
{
    return ControllerResult<std::vector<std::string>>::Success(
        {"CPU_ROM", "GFX_ROM", "WORK_RAM", "VRAM", "PALETTE_RAM", "SOUND_RAM", "SAMPLE_ROM"});
}

ControllerResult<SignalReadResult> SimController::ReadSignal(const std::string &signal) const
{
    auto initResult = EnsureInitialized();
    if (!initResult.ok)
    {
        return ControllerResult<SignalReadResult>::Failure(initResult.errorCode, initResult.errorMessage);
    }

    return ReadSignalValue(signal);
}

ControllerResult<SignalListResult> SimController::ListSignals() const
{
    auto initResult = EnsureInitialized();
    if (!initResult.ok)
    {
        return ControllerResult<SignalListResult>::Failure(initResult.errorCode, initResult.errorMessage);
    }

    SignalListResult result;
    result.mSignals.push_back({"vblank", 1, "alias", "builtin"});
    result.mSignals.push_back({"hblank", 1, "alias", "builtin"});
    result.mSignals.push_back({"reset", 1, "alias", "builtin"});
    result.mSignals.push_back({"rom_load_busy", 1, "alias", "builtin"});
    result.mSignals.push_back({"cpu_ps", 16, "alias", "builtin"});
    result.mSignals.push_back({"cpu_pc", 16, "alias", "builtin"});
    result.mSignals.push_back({"cpu_paused", 1, "alias", "builtin"});
    result.mSignals.push_back({"ss_state_out", 32, "alias", "builtin"});

    auto vpiResult = ListSignalsVpi();
    if (!vpiResult.ok)
    {
        return vpiResult;
    }

    result.mSignals.insert(result.mSignals.end(), vpiResult.value.mSignals.begin(), vpiResult.value.mSignals.end());
    std::sort(result.mSignals.begin(), result.mSignals.end(),
              [](const SignalInfo &a, const SignalInfo &b) { return a.mName < b.mName; });
    return ControllerResult<SignalListResult>::Success(result);
}

ControllerResult<EmptyResult> SimController::SetDipSwitch(uint8_t switchIndex, bool enabled)
{
    auto initResult = EnsureInitialized();
    if (!initResult.ok)
        return initResult;

    if (switchIndex >= 24)
    {
        return ControllerResult<EmptyResult>::Failure("invalid_dipswitch", "DIP switch index must be 0..23");
    }

    uint32_t mask = 1u << switchIndex;
    if (enabled)
        mDipSwitch |= mask;
    else
        mDipSwitch &= ~mask;

    gSimCore.mTop->dipswitch = mDipSwitch;
    return ControllerResult<EmptyResult>::Success({});
}

ControllerResult<EmptyResult> SimController::SetDipSwitches(uint32_t value)
{
    auto initResult = EnsureInitialized();
    if (!initResult.ok)
        return initResult;

    mDipSwitch = value & 0xffffff;
    gSimCore.mTop->dipswitch = mDipSwitch;
    return ControllerResult<EmptyResult>::Success({});
}

ControllerResult<InputStateResult> SimController::GetInputState() const
{
    InputStateResult result;
    result.mButtons = ImguiGetButtons();
    for (int i = 0; i < 3; i++)
        result.mOtherPlayers[i] = mOtherPlayers[i];
    return ControllerResult<InputStateResult>::Success(result);
}

// Input names: "left", "right", "up", "down", "button1".."button4" (aliases
// btn1/a ...) for player 1, optionally prefixed "p1_".."p4_" for other
// players; "start"/"coin" (player 1) and "start1".."start4"/"coin1".."coin4".
// Player 1 and the start/coin bits live in the imgui button word (keyboard
// driven); players 2-4 directions/buttons live in mOtherPlayers.
ControllerResult<InputBits> SimController::ParseInputBits(const std::string &fullName) const
{
    if (fullName == "start" || fullName == "start1")
        return ControllerResult<InputBits>::Success({0, BTN_START1});
    if (fullName == "coin" || fullName == "coin1")
        return ControllerResult<InputBits>::Success({0, BTN_COIN1});
    for (int i = 2; i <= 4; i++)
    {
        if (fullName == "start" + std::to_string(i))
            return ControllerResult<InputBits>::Success({0, (uint32_t)BTN_START1 << (i - 1)});
        if (fullName == "coin" + std::to_string(i))
            return ControllerResult<InputBits>::Success({0, (uint32_t)BTN_COIN1 << (i - 1)});
    }

    int player = 0;
    std::string name = fullName;
    if (name.size() > 3 && name[0] == 'p' && name[1] >= '1' && name[1] <= '4' && name[2] == '_')
    {
        player = name[1] - '1';
        name = name.substr(3);
    }

    uint32_t bits = 0;
    if (name == "right")
        bits = BTN_RIGHT;
    else if (name == "left")
        bits = BTN_LEFT;
    else if (name == "down")
        bits = BTN_DOWN;
    else if (name == "up")
        bits = BTN_UP;
    else if (name == "button1" || name == "btn1" || name == "a")
        bits = BTN_BTN1;
    else if (name == "button2" || name == "btn2" || name == "b")
        bits = BTN_BTN2;
    else if (name == "button3" || name == "btn3" || name == "x")
        bits = BTN_BTN3;
    else if (name == "button4" || name == "btn4" || name == "y")
        bits = BTN_BTN4;
    else
        return ControllerResult<InputBits>::Failure("invalid_input", "Unknown input: " + fullName);

    return ControllerResult<InputBits>::Success({player, bits});
}

void SimController::SetInputBits(const InputBits &input, bool pressed)
{
    if (input.mPlayer == 0)
    {
        if (pressed)
            ImguiSetButtonBits(input.mBits);
        else
            ImguiClearButtonBits(input.mBits);
    }
    else
    {
        uint16_t &state = mOtherPlayers[input.mPlayer - 1];
        if (pressed)
            state |= input.mBits;
        else
            state &= ~input.mBits;
    }
}

void SimController::ApplyInputState() const
{
    if (!mInitialized)
        return;

    uint32_t buttons = ImguiGetButtons();
    gSimCore.mTop->p1_input = buttons & 0x3ff;
    gSimCore.mTop->p2_input = mOtherPlayers[0] & 0x3ff;
    gSimCore.mTop->p3_input = mOtherPlayers[1] & 0x3ff;
    gSimCore.mTop->p4_input = mOtherPlayers[2] & 0x3ff;
    gSimCore.mTop->start = (buttons / BTN_START1) & 0xf;
    gSimCore.mTop->coin = (buttons / BTN_COIN1) & 0xf;
}

ControllerResult<EmptyResult> SimController::SetInput(const std::string &name, bool pressed)
{
    auto initResult = EnsureInitialized();
    if (!initResult.ok)
        return initResult;

    auto bitResult = ParseInputBits(name);
    if (!bitResult.ok)
        return ControllerResult<EmptyResult>::Failure(bitResult.errorCode, bitResult.errorMessage);

    SetInputBits(bitResult.value, pressed);
    ApplyInputState();
    return ControllerResult<EmptyResult>::Success({});
}

ControllerResult<EmptyResult> SimController::ClearInput(const std::string &name)
{
    return SetInput(name, false);
}

ControllerResult<RunResult> SimController::PressInput(const std::string &name)
{
    auto initResult = EnsureInitialized();
    if (!initResult.ok)
        return ControllerResult<RunResult>::Failure(initResult.errorCode, initResult.errorMessage);

    auto bitResult = ParseInputBits(name);
    if (!bitResult.ok)
        return ControllerResult<RunResult>::Failure(bitResult.errorCode, bitResult.errorMessage);

    RunResult totalResult;

    SetInputBits(bitResult.value, true);
    ApplyInputState();

    auto pressedResult = RunFrames(2);
    if (!pressedResult.ok)
        return pressedResult;
    totalResult.mTicksExecuted += pressedResult.value.mTicksExecuted;
    totalResult.mFramesExecuted += pressedResult.value.mFramesExecuted;
    if (pressedResult.value.mReason != RunStopReason::COMPLETED)
    {
        totalResult.mReason = pressedResult.value.mReason;
        SetInputBits(bitResult.value, false);
        ApplyInputState();
        return ControllerResult<RunResult>::Success(totalResult);
    }

    SetInputBits(bitResult.value, false);
    ApplyInputState();

    auto releasedResult = RunFrames(2);
    if (!releasedResult.ok)
        return releasedResult;
    totalResult.mTicksExecuted += releasedResult.value.mTicksExecuted;
    totalResult.mFramesExecuted += releasedResult.value.mFramesExecuted;
    totalResult.mReason = releasedResult.value.mReason;

    return ControllerResult<RunResult>::Success(totalResult);
}

uint32_t SimController::GetDipSwitches() const
{
    return mDipSwitch;
}

ControllerResult<StateListResult> SimController::ListStates() const
{
#if !defined(SIM_HAS_SAVESTATES)
    return ControllerResult<StateListResult>::Failure("unsupported", kSavestatesUnsupported);
#else
    auto initResult = EnsureInitialized();
    if (!initResult.ok)
    {
        return ControllerResult<StateListResult>::Failure(initResult.errorCode, initResult.errorMessage);
    }

    StateListResult result;
    result.mStates = mStateManager->GetStateFiles();
    return ControllerResult<StateListResult>::Success(result);
#endif
}

ControllerResult<EmptyResult> SimController::SaveState(const std::string &filename)
{
#if !defined(SIM_HAS_SAVESTATES)
    return ControllerResult<EmptyResult>::Failure("unsupported", kSavestatesUnsupported);
#else
    auto initResult = EnsureInitialized();
    if (!initResult.ok)
        return initResult;

    if (!mStateManager->SaveState(filename.c_str()))
    {
        return ControllerResult<EmptyResult>::Failure("save_failed", "state save did not complete (see [sim-state] log)");
    }
    return ControllerResult<EmptyResult>::Success({});
#endif
}

ControllerResult<EmptyResult> SimController::LoadState(const std::string &filename)
{
#if !defined(SIM_HAS_SAVESTATES)
    return ControllerResult<EmptyResult>::Failure("unsupported", kSavestatesUnsupported);
#else
    auto initResult = EnsureInitialized();
    if (!initResult.ok)
        return initResult;

    if (!mStateManager->RestoreState(filename.c_str()))
    {
        return ControllerResult<EmptyResult>::Failure("load_failed", "state restore did not complete (see [sim-state] log)");
    }
    return ControllerResult<EmptyResult>::Success({});
#endif
}

ControllerResult<EmptyResult> SimController::SaveNvram(const std::string &filename)
{
    (void)filename;
    return ControllerResult<EmptyResult>::Failure("unsupported", "nvram/hiscore is not wired up in the M90 sim yet");
}

ControllerResult<EmptyResult> SimController::LoadNvram(const std::string &filename)
{
    (void)filename;
    return ControllerResult<EmptyResult>::Failure("unsupported", "nvram/hiscore is not wired up in the M90 sim yet");
}

ControllerResult<EmptyResult> SimController::StartTrace(const std::string &filename, int depth)
{
    auto initResult = EnsureInitialized();
    if (!initResult.ok)
        return initResult;

    gSimCore.StartTrace(filename.c_str(), depth);
    return ControllerResult<EmptyResult>::Success({});
}

ControllerResult<EmptyResult> SimController::StopTrace()
{
    auto initResult = EnsureInitialized();
    if (!initResult.ok)
        return initResult;

    gSimCore.StopTrace();
    return ControllerResult<EmptyResult>::Success({});
}

ControllerResult<EmptyResult> SimController::StartAudioCapture(const std::string &filename)
{
    auto initResult = EnsureInitialized();
    if (!initResult.ok)
        return initResult;

    if (!gSimCore.StartAudioCapture(filename.c_str()))
    {
        return ControllerResult<EmptyResult>::Failure("audio_capture_failed", "Failed to start audio capture: " + filename);
    }

    return ControllerResult<EmptyResult>::Success({});
}

ControllerResult<EmptyResult> SimController::StopAudioCapture()
{
    auto initResult = EnsureInitialized();
    if (!initResult.ok)
        return initResult;

    gSimCore.StopAudioCapture();
    return ControllerResult<EmptyResult>::Success({});
}

ControllerResult<ScreenshotResult> SimController::SaveScreenshot(const std::string &path)
{
    auto initResult = EnsureInitialized();
    if (!initResult.ok)
    {
        return ControllerResult<ScreenshotResult>::Failure(initResult.errorCode, initResult.errorMessage);
    }

    gSimCore.mVideo->UpdateTexture();
    if (!gSimCore.mVideo->SaveScreenshot(path.c_str()))
    {
        return ControllerResult<ScreenshotResult>::Failure("screenshot_failed", "Failed to save screenshot: " + path);
    }

    ScreenshotResult result;
    result.mPath = path;
    return ControllerResult<ScreenshotResult>::Success(result);
}

ControllerResult<FlipResult> SimController::SetFlip(bool flipX, bool flipY)
{
    auto initResult = EnsureInitialized();
    if (!initResult.ok)
    {
        return ControllerResult<FlipResult>::Failure(initResult.errorCode, initResult.errorMessage);
    }

    // Display-side flip (the video window's checkboxes).
    gSimCore.mVideo->mFlipX = flipX;
    gSimCore.mVideo->mFlipY = flipY;

    FlipResult result;
    result.mFlipX = flipX;
    result.mFlipY = flipY;
    return ControllerResult<FlipResult>::Success(result);
}

ControllerResult<SignalReadResult> SimController::ReadSignalValue(const std::string &signal) const
{
    auto builtinResult = ReadSignalValueBuiltin(signal);
    if (builtinResult.ok)
    {
        return builtinResult;
    }

    return ReadSignalValueVpi(signal);
}

ControllerResult<SignalReadResult> SimController::ReadSignalValueBuiltin(const std::string &signal) const
{
    SignalReadResult result;
    result.mSignal = signal;
    result.mWidth = 1;

    if (signal == "vblank")
    {
        result.mValue = gSimCore.mTop->vblank;
    }
    else if (signal == "hblank")
    {
        result.mValue = gSimCore.mTop->hblank;
    }
    else if (signal == "reset")
    {
        result.mValue = gSimCore.mTop->reset;
    }
    else if (signal == "rom_load_busy")
    {
        result.mValue = gSimCore.mTop->ioctl_download;
    }
    else if (signal == "cpu_ps")
    {
        result.mValue = gSimCore.GetCpuRegs().ps;
        result.mWidth = 16;
    }
    else if (signal == "cpu_pc")
    {
        result.mValue = gSimCore.GetCpuRegs().pc;
        result.mWidth = 16;
    }
    else if (signal == "cpu_paused")
    {
        result.mValue = gSimCore.mTop->cpu_paused;
    }
    else if (signal == "ss_state_out")
    {
        result.mValue = gSimCore.mTop->ss_state_out;
        result.mWidth = 32;
    }
    else
    {
        return ControllerResult<SignalReadResult>::Failure("invalid_signal", "Unknown built-in signal: " + signal);
    }

    std::ostringstream valueHex;
    valueHex << std::hex << result.mValue;
    result.mValueHex = valueHex.str();
    return ControllerResult<SignalReadResult>::Success(result);
}

vpiHandle SimController::LookupVpiHandle(const std::string &signal) const
{
    auto it = mVpiHandleCache.find(signal);
    if (it != mVpiHandleCache.end())
    {
        return it->second;
    }

    const std::string candidates[] = {
        signal,
        signal.rfind("TOP.", 0) == 0 ? signal : "TOP." + signal,
        signal.rfind("sim_top.", 0) == 0 ? signal : "sim_top." + signal,
        signal.rfind("TOP.", 0) == 0 || signal.rfind("sim_top.", 0) == 0 ? signal : "TOP.sim_top." + signal,
    };

    for (const auto &candidate : candidates)
    {
        vpiHandle handle = vpi_handle_by_name(const_cast<PLI_BYTE8 *>(candidate.c_str()), nullptr);
        if (handle != nullptr)
        {
            mVpiHandleCache[signal] = handle;
            return handle;
        }
    }

    return nullptr;
}

ControllerResult<SignalReadResult> SimController::ReadSignalValueVpi(const std::string &signal) const
{
    vpiHandle handle = LookupVpiHandle(signal);
    if (handle == nullptr)
    {
        return ControllerResult<SignalReadResult>::Failure(
            "invalid_signal", "Unknown signal: " + signal + " (also tried TOP." + signal + ")");
    }

    int width = vpi_get(vpiSize, handle);
    if (width <= 0)
    {
        return ControllerResult<SignalReadResult>::Failure("signal_read_failed", "Failed to determine signal width: " + signal);
    }
    if (width > 64)
    {
        return ControllerResult<SignalReadResult>::Failure("signal_too_wide", "Signal is wider than 64 bits: " + signal);
    }

    s_vpi_value value;
    value.format = vpiHexStrVal;
    vpi_get_value(handle, &value);
    if (value.value.str == nullptr)
    {
        return ControllerResult<SignalReadResult>::Failure("signal_read_failed", "Failed to read signal value: " + signal);
    }

    std::string valueHex = value.value.str;
    for (char c : valueHex)
    {
        if (c == 'x' || c == 'X' || c == 'z' || c == 'Z')
        {
            return ControllerResult<SignalReadResult>::Failure("signal_has_unknown_bits", "Signal has X/Z bits: " + signal);
        }
    }

    uint64_t parsedValue = 0;
    std::stringstream stream;
    stream << std::hex << valueHex;
    stream >> parsedValue;
    if (stream.fail())
    {
        return ControllerResult<SignalReadResult>::Failure("signal_read_failed", "Failed to parse signal value: " + signal);
    }

    SignalReadResult result;
    result.mSignal = signal;
    result.mValue = parsedValue;
    result.mWidth = static_cast<uint32_t>(width);
    result.mValueHex = valueHex;
    return ControllerResult<SignalReadResult>::Success(result);
}

ControllerResult<SignalListResult> SimController::ListSignalsVpi() const
{
    SignalListResult result;
    std::set<std::string> seen;

    vpiHandle moduleIter = vpi_iterate(vpiModule, nullptr);
    if (moduleIter == nullptr)
    {
        return ControllerResult<SignalListResult>::Failure("signal_list_failed", "Failed to enumerate VPI modules");
    }

    while (vpiHandle moduleHandle = vpi_scan(moduleIter))
    {
        CollectVpiSignalsRecursive(moduleHandle, result.mSignals, seen);
    }

    return ControllerResult<SignalListResult>::Success(result);
}

bool SimController::EvaluateCondition(const Condition &condition) const
{
    switch (condition.mType)
    {
    case Condition::Type::SIGNAL_EQUALS:
    {
        auto signalResult = ReadSignalValue(condition.mSignal);
        return signalResult.ok && signalResult.value.mValue == condition.mValue;
    }
    case Condition::Type::SIGNAL_NOT_EQUALS:
    {
        auto signalResult = ReadSignalValue(condition.mSignal);
        return signalResult.ok && signalResult.value.mValue != condition.mValue;
    }
    case Condition::Type::SIGNAL_LESS_THAN:
    {
        auto signalResult = ReadSignalValue(condition.mSignal);
        return signalResult.ok && signalResult.value.mValue < condition.mValue;
    }
    case Condition::Type::SIGNAL_LESS_EQUAL:
    {
        auto signalResult = ReadSignalValue(condition.mSignal);
        return signalResult.ok && signalResult.value.mValue <= condition.mValue;
    }
    case Condition::Type::SIGNAL_GREATER_THAN:
    {
        auto signalResult = ReadSignalValue(condition.mSignal);
        return signalResult.ok && signalResult.value.mValue > condition.mValue;
    }
    case Condition::Type::SIGNAL_GREATER_EQUAL:
    {
        auto signalResult = ReadSignalValue(condition.mSignal);
        return signalResult.ok && signalResult.value.mValue >= condition.mValue;
    }
    case Condition::Type::CPU_PC_EQUALS:
        return gSimCore.GetCpuLinearPc() == condition.mValue;
    case Condition::Type::CPU_PC_IN_RANGE:
    {
        uint32_t pc = gSimCore.GetCpuLinearPc();
        return pc >= condition.mValue && pc < condition.mValue2;
    }
    case Condition::Type::CPU_PC_OUT_OF_RANGE:
    {
        uint32_t pc = gSimCore.GetCpuLinearPc();
        return pc < condition.mValue || pc >= condition.mValue2;
    }
    case Condition::Type::AND:
        for (const auto &child : condition.mChildren)
        {
            if (!EvaluateCondition(child))
                return false;
        }
        return true;
    case Condition::Type::OR:
        for (const auto &child : condition.mChildren)
        {
            if (EvaluateCondition(child))
                return true;
        }
        return false;
    case Condition::Type::NOT:
        return !condition.mChildren.empty() && !EvaluateCondition(condition.mChildren[0]);
    }
    return false;
}

RunStopReason SimController::ConvertTickStopReason(TickStopReason reason) const
{
    switch (reason)
    {
    case TickStopReason::COMPLETED:
        return RunStopReason::COMPLETED;
    case TickStopReason::WATCHPOINT_HIT:
        return RunStopReason::WATCHPOINT_HIT;
    case TickStopReason::CONDITION_MET:
        return RunStopReason::CONDITION_MET;
    case TickStopReason::TIMEOUT:
        return RunStopReason::TIMEOUT;
    }
    return RunStopReason::ERROR;
}
