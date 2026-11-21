
#include "sim_core.h"
#include "games.h"
#include "sim_hierarchy.h"
#include "M90.h"
#include "M90___024root.h"
#include "M90__Syms.h"
#include "verilated.h"
#include "verilated_fst_c.h"
#include "sim_sdram.h"
#include "sim_ddr.h"
#include "sim_video.h"
#include "sim_audio_capture.h"

#include <cstring>
#include <cstdio>

// Global instance
SimCore gSimCore;

// SimCore implementation
SimCore::SimCore()
    : mTop(nullptr), mVideo(nullptr), mSDRAM(nullptr), mContextp(nullptr), mArgc(0), mArgv(nullptr),
      mTotalTicks(0), mTraceActive(false),
      mTraceDepth(1), mSimulationRun(false), mSimulationStep(false), mSimulationStepSize(100000), mSimulationStepVblank(false),
      mSystemPause(false), mSimulationWpSet(false), mSimulationWpAddr(0), mSignalWatchpointCallback()
{
    strcpy(mTraceFilename, "sim.fst");
}

void SimCore::SetCommandArgs(int argc, char **argv)
{
    mArgc = argc;
    mArgv = argv;
}

SimCore::~SimCore()
{
    Shutdown();
}

void SimCore::Init()
{
    mContextp = new VerilatedContext;
    mContextp->commandArgs(mArgc, mArgv);
    mTop = new M90{mContextp};
    mTfp = nullptr;

    for (int i = 0; i < (int)MemoryRegion::COUNT; i++)
    {
        SetMemory((MemoryRegion)i, std::make_unique<MemoryNull>());
    }

    // Create memory subsystems
    mSDRAM = std::make_unique<SimSDRAM>(32 * 1024 * 1024);
    // 64-bit DDR window used by the savestate streamer (slots at 0x3E000000)
    mDDRMemory = std::make_unique<SimDDR>(0x30000000, 256 * 1024 * 1024);
    mVideo = std::make_unique<SimVideo>();
    mAudioCapture = std::make_unique<SimAudioCapture>();

    // Debug enables default on (mirrors the OSD debug page defaults)
    mTop->dbg_en_layers = 0x3;
    mTop->dbg_solid_sprites = 0;

    auto *syms = mTop->rootp->vlSymsp;

    // SDRAM-backed regions (rtl/board_pkg.sv LOAD_REGIONS)
    SetMemory(MemoryRegion::CPU_ROM, std::make_unique<MemorySlice>(*mSDRAM, CPU_ROM_SDR_BASE, 1024 * 1024));
    SetMemory(MemoryRegion::GFX_ROM, std::make_unique<MemorySlice>(*mSDRAM, GFX_ROM_SDR_BASE, 4 * 1024 * 1024));

    // BRAM-backed regions (verilated singleport_ram instances).  CPU work RAM
    // is two byte lanes; Memory16b reads even bytes from its second argument.
    SetMemory(MemoryRegion::WORK_RAM,
              std::make_unique<Memory16b>(syms->TOP__sim_top__m90_inst__cpu_ram_1.ram.m_storage,
                                          syms->TOP__sim_top__m90_inst__cpu_ram_0.ram.m_storage, 64 * 1024));
    SetMemory(MemoryRegion::VRAM,
              std::make_unique<Memory16w>(syms->TOP__sim_top__m90_inst__ga25__vram.ram.m_storage, 64 * 1024));
    SetMemory(MemoryRegion::PALETTE_RAM,
              std::make_unique<Memory16w>(syms->TOP__sim_top__m90_inst__palram.ram.m_storage, 4 * 1024));
    SetMemory(MemoryRegion::SOUND_RAM,
              std::make_unique<Memory8b>(syms->TOP__sim_top__m90_inst__sound__sound_ram_rom.ram.m_storage, 65536));
    SetMemory(MemoryRegion::SAMPLE_ROM,
              std::make_unique<Memory8b>(syms->TOP__sim_top__m90_inst__sound__sample_rom.ram.m_storage, 131072));
}

// One 120MHz-domain service step: models the SDRAM controller channels the
// core uses (ch2/ch4 are unused on M90).  Must run before the posedge eval so
// a 1-cycle rdy pulse is seen exactly once.
void SimCore::ServiceSdramChannels()
{
    // ch1: GA25 background/sprite gfx, 32 or 64-bit reads (sdr_bg_64bit; the
    // upper half is ignored by the core for 32-bit requests)
    {
        uint64_t dout;
        uint8_t rdy;
        mSDRAM->UpdateChannelPulse64(0, 3, mTop->sdr_bg_addr, mTop->sdr_bg_req, &dout, &rdy);
        if (rdy)
            mTop->sdr_bg_dout = dout;
        mTop->sdr_bg_rdy = rdy;
    }

    // ch3: cpu rom cache 64-bit reads + rom download 16-bit writes
    {
        uint64_t dout;
        uint8_t rdy;
        mSDRAM->UpdateChannelPulse64RW(2, 3, mTop->sdr_ch3_addr, mTop->sdr_ch3_req, mTop->sdr_ch3_rnw,
                                       mTop->sdr_ch3_be, mTop->sdr_ch3_din, &dout, &rdy);
        if (rdy)
        {
            if (mTop->sdr_ch3_rnw)
                mTop->sdr_ch3_dout = dout;
            mLastCpuSdrAddr = mSDRAM->mPulseCh[2].addr;
            mLastCpuSdrRead = mSDRAM->mPulseCh[2].rnw != 0;
            mLastCpuSdrValid = true;
        }
        mTop->sdr_ch3_rdy = rdy;
    }
}

TickResult SimCore::TickOneCycle()
{
    mTotalTicks++;

    // Service the savestate DDR window once per clk_sys cycle (reserved for
    // core savestate support; the ports are tied off until then).
    {
        uint64_t rdata = mTop->ddr_rdata;
        uint8_t busy = 0, readComplete = 0;
        mDDRMemory->Clock(mTop->ddr_addr, mTop->ddr_wdata, rdata, mTop->ddr_read != 0, mTop->ddr_write != 0,
                          busy, readComplete, mTop->ddr_burstcnt, mTop->ddr_byteenable);
        mTop->ddr_rdata = rdata;
        mTop->ddr_busy = busy;
        mTop->ddr_read_complete = readComplete;
    }

    // One tick = one clk_sys (40MHz) period = three clk_ram (120MHz) periods.
    // Both clocks come from the same PLL, phase aligned: they rise together at
    // step 0.
    for (int step = 0; step < 3; step++)
    {
        ServiceSdramChannels();

        mContextp->timeInc(1);
        mTop->clk_ram = 1;
        if (step == 0)
            mTop->clk_sys = 1;
        mTop->eval();
        if (mTfp)
            mTfp->dump(mContextp->time());

        mContextp->timeInc(1);
        mTop->clk_ram = 0;
        if (step == 1)
            mTop->clk_sys = 0;
        mTop->eval();
        if (mTfp)
            mTfp->dump(mContextp->time());
    }

    mVideo->Clock(mTop->ce_pixel != 0, mTop->hblank != 0, mTop->vblank != 0, mTop->red, mTop->green, mTop->blue);

    if (mAudioCapture)
    {
        mAudioCapture->Tick(mTotalTicks, true,
                            static_cast<int16_t>(mTop->audio_l),
                            static_cast<int16_t>(mTop->audio_r));
    }

    if (mSimulationWpSet && mLastCpuSdrValid && (int)mLastCpuSdrAddr == mSimulationWpAddr)
    {
        mLastCpuSdrValid = false;
        mSimulationRun = false;
        mSimulationStep = false;
        return {TickStopReason::WATCHPOINT_HIT, 1};
    }

    if (mSignalWatchpointCallback && mSignalWatchpointCallback())
    {
        mSimulationRun = false;
        mSimulationStep = false;
        return {TickStopReason::WATCHPOINT_HIT, 1};
    }

    return {TickStopReason::COMPLETED, 1};
}

uint32_t SimCore::GetCpuLinearPc() const
{
    if (!mTop)
        return 0;
    return mTop->rootp->vlSymsp->TOP__sim_top__m90_inst__v35__core.ir_addr_c & 0xfffff;
}

SimCore::CpuRegs SimCore::GetCpuRegs() const
{
    CpuRegs regs = {};
    if (!mTop)
        return regs;

    const auto &syms = *mTop->rootp->vlSymsp;
    const auto &eu = syms.TOP__sim_top__m90_inst__v35__core__eu;
    const auto &rf = syms.TOP__sim_top__m90_inst__v35__core__regram;

    regs.psw = eu.psw;
    regs.ps = eu.ps;
    regs.ss = eu.ss;
    regs.ds0 = eu.ds0;
    regs.ds1 = eu.ds1;

    // The current bank (PSW.RB) is 16 words of register RAM: AW at word 0Fh
    // down to IY at word 08h (rtl/V35/v35_regram.sv)
    const int bank = (regs.psw >> 12) & 7;
    auto word = [&](int slot) -> uint16_t {
        const int index = (bank << 4) | slot;
        return (uint16_t)(rf.ae[index] | (rf.ao[index] << 8));
    };
    regs.aw = word(0xf);
    regs.cw = word(0xe);
    regs.dw = word(0xd);
    regs.bw = word(0xc);
    regs.sp = word(0xb);
    regs.bp = word(0xa);
    regs.ix = word(0x9);
    regs.iy = word(0x8);

    regs.pc = (uint16_t)(GetCpuLinearPc() - ((uint32_t)regs.ps << 4));
    return regs;
}

TickResult SimCore::Tick(int count)
{
    TickResult result{TickStopReason::COMPLETED, 0};

    for (int i = 0; i < count; i++)
    {
        TickResult tickResult = TickOneCycle();
        result.mTicksExecuted += tickResult.mTicksExecuted;
        if (tickResult.mReason != TickStopReason::COMPLETED)
        {
            result.mReason = tickResult.mReason;
            return result;
        }
    }

    return result;
}

TickResult SimCore::TickUntil(std::function<bool()> until, int limit)
{
    int count = 0;
    while (!until())
    {
        count++;
        if (count == limit)
        {
            return {TickStopReason::TIMEOUT, count - 1};
        }

        TickResult tickResult = Tick(1);
        if (tickResult.mReason != TickStopReason::COMPLETED)
        {
            tickResult.mTicksExecuted = count;
            return tickResult;
        }
    }
    return {TickStopReason::CONDITION_MET, count};
}

void SimCore::Shutdown()
{
    if (mTfp)
    {
        mTfp->close();
        mTfp.reset();
    }

    if (mTop)
    {
        mTop->final();
        delete mTop;
        mTop = nullptr;
    }

    if (mContextp)
    {
        delete mContextp;
        mContextp = nullptr;
    }

    // Reset member objects
    mAudioCapture.reset();
    mSDRAM.reset();
    mVideo.reset();
    mSignalWatchpointCallback = nullptr;
}

void SimCore::SetSignalWatchpointCallback(std::function<bool()> callback)
{
    mSignalWatchpointCallback = std::move(callback);
}

void SimCore::StartTrace(const char *filename, int depth)
{
    if (!mContextp || !mTop)
        return;

    if (mTfp)
    {
        mTfp->close();
        mTfp.reset();
    }

    strcpy(mTraceFilename, filename);
    mTraceDepth = depth;

    mTfp = std::make_unique<VerilatedFstC>();
    mTop->trace(mTfp.get(), mTraceDepth);
    mTfp->open(mTraceFilename);
    mTraceActive = true;
}

void SimCore::StopTrace()
{
    if (mTfp)
    {
        mTfp->close();
        mTfp.reset();
    }
    mTraceActive = false;
}

bool SimCore::StartAudioCapture(const char *filename, uint64_t simClockHz)
{
    if (!mAudioCapture)
    {
        mAudioCapture = std::make_unique<SimAudioCapture>();
    }
    return mAudioCapture->Start(filename, simClockHz);
}

void SimCore::StopAudioCapture()
{
    if (mAudioCapture)
    {
        mAudioCapture->Stop();
    }
}

bool SimCore::IsAudioCaptureActive() const
{
    return mAudioCapture && mAudioCapture->IsActive();
}

bool SimCore::SendIOCTLData(uint8_t index, const std::vector<uint8_t> &data)
{
    if (!mTop)
    {
        return false;
    }

    printf("Starting ioctl download (index=%d, size=%zu)\n", (int)index, data.size());

    // Start download sequence
    mTop->reset = 1;
    mTop->ioctl_download = 1;
    mTop->ioctl_index = index;
    mTop->ioctl_wr = 0;
    mTop->ioctl_dout = 0;

    // Clock to let the core see download start
    Tick(1);

    // Send each byte.  ioctl_wr must be a single clk_sys pulse: rom_loader
    // consumes a byte on every clk_sys edge that samples wr high.
    for (size_t i = 0; i < data.size(); i++)
    {
        mTop->ioctl_dout = data[i];
        mTop->ioctl_wr = 1;
        Tick(1);
        mTop->ioctl_wr = 0;
        WaitForIOCTLReady();

        // Progress indicator every 256KB
        if ((i & 0x3FFFF) == 0)
        {
            printf("  Sent %zu/%zu bytes\n", i, data.size());
        }
    }

    // End download sequence
    mTop->ioctl_download = 0;
    mTop->reset = 0;
    Tick(1);

    printf("ioctl download complete\n");
    return true;
}

void SimCore::WaitForIOCTLReady()
{
    int timeout = 1000; // Prevent infinite loops

    while (mTop->ioctl_wait && timeout > 0)
    {
        Tick(1);
        timeout--;
    }

    if (timeout == 0)
    {
        printf("Warning: ioctl_wait timeout\n");
    }
}

void SimCore::SetGame(Game game)
{
    mLoadedGame = game;
}

Game SimCore::GetGame() const
{
    return mLoadedGame;
}

const char *SimCore::GetGameName() const
{
    return GameName(GetGame());
}
