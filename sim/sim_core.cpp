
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

#include <algorithm>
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
    SetMemory(MemoryRegion::SAMPLE_ROM, std::make_unique<MemorySlice>(*mSDRAM, SAMPLE_ROM_SDR_BASE, 256 * 1024));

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

}

// One 120MHz-domain service step: models the SDRAM controller channels the
// core uses (ch4 is unused on M90).  Must run before the posedge eval so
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

    // ch2: sample rom cache 64-bit reads
    {
        uint64_t dout;
        uint8_t rdy;
        mSDRAM->UpdateChannelPulse64(1, 3, mTop->sdr_sample_addr, mTop->sdr_sample_req, &dout, &rdy);
        if (rdy)
            mTop->sdr_sample_dout = dout;
        mTop->sdr_sample_rdy = rdy;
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

    CheckRomRead();
    CountWrite();

    // the V35 loads a datum from a CPU ROM read at this clock's edge (see CheckRomRead)
    const auto &m90 = mTop->rootp->vlSymsp->TOP__sim_top__m90_inst;
    const auto &bus = mTop->rootp->vlSymsp->TOP__sim_top__m90_inst__v35__core__bus;
    const bool romLoad = bus.done_ld && !bus.n_internal && m90.cpu_rom_read;
    const uint32_t romAddr = m90.cpu_rom_addr;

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

    DebugLinkTick(romLoad, romAddr);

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

// Runs before the clk_sys posedge, so the signals are the values that edge samples: when the
// V35's datum register loads from the pins during a ROM read, the word must be the ROM's.
void SimCore::CheckRomRead()
{
    const auto &m90 = mTop->rootp->vlSymsp->TOP__sim_top__m90_inst;
    const auto &bus = mTop->rootp->vlSymsp->TOP__sim_top__m90_inst__v35__core__bus;
    RomReadCheck &c = mRomReadCheck;
    if (m90.deferred_ce > c.maxDeferredCe)
        c.maxDeferredCe = m90.deferred_ce;
    c.readAge = m90.cpu_rom_read ? c.readAge + 1 : 0;
    if (!bus.done_ld || bus.n_internal || !m90.cpu_rom_read)
        return;
    if (c.readAge < c.minReadAge)
        c.minReadAge = c.readAge;
    uint32_t addr = m90.cpu_rom_addr & 0xffffe;
    uint16_t expected = mSDRAM->ReadWord(addr);
    c.checked++;
    if (m90.cpu_mem_in == expected)
        return;
    if (c.mismatches++ == 0)
    {
        c.firstTick = mTotalTicks;
        c.firstAddr = addr;
        c.firstGot = m90.cpu_mem_in;
        c.firstExpected = expected;
    }
}

void SimCore::CountWrite()
{
    const auto &m90 = mTop->rootp->vlSymsp->TOP__sim_top__m90_inst;
    WriteStats &w = mWriteStats;
    w.ticks++;
    if (m90.IOWR && !w.prevIowr)
        w.ioWrites++;
    if (m90.MWR && !w.prevMwr)
    {
        const uint32_t a = m90.cpu_mem_addr;
        const int field = a >= 0xc0000 ? 6 : a >> 17;
        const char *region = (a >> 16) == 0xa ? "ram" : (a >> 16) == 0xd ? "vram" : (a >> 16) == 0xe ? "palette" : "other";
        const char *lanes = (a & 1) ? "hi" : m90.cpu_n_ube ? "lo" : "word";
        w.counts["field" + std::to_string(field) + " " + region + " " + lanes]++;
    }
    w.prevMwr = m90.MWR;
    w.prevIowr = m90.IOWR;

    // the instruction making a cycle is the one at its request: by the time the cycle starts on
    // the pins the EU may have moved on
    const auto &bus = mTop->rootp->vlSymsp->TOP__sim_top__m90_inst__v35__core__bus;
    if (bus.req_v && (!w.prevReqV || w.prevReqAck))
        w.reqPc = GetCpuLinearPc();
    w.prevReqV = bus.req_v;
    w.prevReqAck = bus.req_ack;

    // a GA25 cycle: count the CPU's clock enables (two a CPU clock) while READY is low
    if (m90.cpu_ga25_cycle)
    {
        if (!w.inGa25)
        {
            w.inGa25 = true;
            w.ga25Write = false;
            w.ga25Halves = 0;
            w.ga25Pc = w.reqPc;
        }
        if (m90.MWR)
            w.ga25Write = true;
        if (m90.ce_cpu && !m90.ga25_mem_ready)
            w.ga25Halves++;
    }
    else if (w.inGa25)
    {
        w.inGa25 = false;
        char key[96];
        snprintf(key, sizeof(key), "%s %u.%u %05X %s", w.ga25Write ? "wr" : "rd", w.ga25Halves / 2,
                 (w.ga25Halves & 1) * 5, w.ga25Pc, InstructionBytes(w.ga25Pc).c_str());
        w.ga25[key]++;
    }
}

// The instruction at a linear address in the CPU ROM: its prefixes and opcode (translated by the
// secure mode's table when the PSW's MD is 0), then the next two bytes as they are
std::string SimCore::InstructionBytes(uint32_t linear) const
{
    if (linear >= 0x80000)
        return "?";
    const auto &queue = mTop->rootp->vlSymsp->TOP__sim_top__m90_inst__v35__core____SYM__queue;
    const bool secure = !(mTop->rootp->vlSymsp->TOP__sim_top__m90_inst__v35__core__eu.psw & 0x8000);
    auto isPrefix = [](uint8_t op) {
        return op == 0x26 || op == 0x2e || op == 0x36 || op == 0x3e || op == 0xf0 || op == 0xf2 || op == 0xf3 ||
               op == 0x64 || op == 0x65;
    };
    uint8_t bytes[8];
    const_cast<SimCore *>(this)->Memory(MemoryRegion::CPU_ROM).Read(linear, sizeof(bytes), bytes);
    std::string out;
    char hex[4];
    // ir_addr_c is the opcode's address, past its prefixes: the bytes before it that read as
    // prefixes, in brackets (a guess: an earlier instruction's last bytes can read as one too)
    std::string before;
    for (uint32_t back = 1; back <= 2 && back <= linear; back++)
    {
        uint8_t b;
        const_cast<SimCore *>(this)->Memory(MemoryRegion::CPU_ROM).Read(linear - back, 1, &b);
        const uint8_t op = secure ? queue.tt0[b] : b;
        if (!isPrefix(op))
            break;
        snprintf(hex, sizeof(hex), "%02X", op);
        before = std::string(hex) + (before.empty() ? "" : " ") + before;
    }
    if (!before.empty())
        out = "[" + before + "] ";
    int i = 0;
    for (; i < 6; i++)
    {
        const uint8_t op = secure ? queue.tt0[bytes[i]] : bytes[i];
        snprintf(hex, sizeof(hex), "%02X", op);
        out += hex;
        if (!isPrefix(op))
            break;
        out += ' ';
    }
    for (int j = i + 1; j < i + 3 && j < 8; j++)
    {
        snprintf(hex, sizeof(hex), " %02x", bytes[j]);
        out += hex;
    }
    return out;
}

// Debug link. The PicoROM's comms registers (firmware comms.cpp) are a 1K block of its 8-bit ROM:
//   000 magic "PICO", 004 active, 008 pending, 00C in_seq, 010 out_seq (32-bit, LSB first)
//   200 in_byte: the next byte to the program; reading it takes the byte
//   300 out_area: the program sends byte b by reading 300+b
// The PicoROM holds the even bytes of the V35's ROM, so register byte r is CPU ROM byte base+2r.
namespace
{
constexpr uint32_t DL_ACTIVE = 0x004;
constexpr uint32_t DL_PENDING = 0x008;
constexpr uint32_t DL_IN_SEQ = 0x00c;
constexpr uint32_t DL_OUT_SEQ = 0x010;
constexpr uint32_t DL_IN_BYTE = 0x200;
constexpr uint32_t DL_OUT_AREA = 0x300;
constexpr uint32_t DL_ROM_MASK = 0xfffff;
} // namespace

// Writes one register byte to the CPU ROM in SDRAM, and to rom_cache's copy if the line is cached
// (the PicoROM's ROM has no cache, so the program must see the new value on its next read)
void SimCore::DebugLinkWriteReg(uint32_t offset, uint8_t value)
{
    const uint32_t addr = (mDebugLinkBase + offset * 2) & DL_ROM_MASK;
    Memory(MemoryRegion::CPU_ROM).Write(addr, 1, &value);

    // rom_cache: 256 lines of 8 bytes, index address bits 10-3, tag {valid, version, address bits 19-11}
    auto &cache = mTop->rootp->vlSymsp->TOP__sim_top__m90_inst__rom_cache;
    const uint32_t index = (addr >> 3) & 0xff;
    const uint32_t tag = (1u << 11) | ((uint32_t)cache.version << 9) | ((addr >> 11) & 0x1ff);
    if (cache.cache_tag[index] == tag)
    {
        const int shift = (addr & 7) * 8;
        cache.cache_data[index] = (cache.cache_data[index] & ~(0xffull << shift)) | ((uint64_t)value << shift);
    }
}

void SimCore::DebugLinkStart(uint32_t deviceAddr)
{
    // the firmware rounds the address down to the block's 1K
    mDebugLinkBase = ((deviceAddr & ~0x3ffu) * 2) & DL_ROM_MASK;
    mDebugLinkEnabled = true;
    mDebugLinkInSeq = 0;
    mDebugLinkOutSeq = 0;
    mDebugLinkPresent = true;
    mDebugLinkTx.clear();
    mDebugLinkRx.clear();
    mDebugLinkPrevRead = false;

    DebugLinkWriteReg(DL_ACTIVE, 0);
    DebugLinkWriteReg(DL_PENDING, 0);
    DebugLinkWriteReg(DL_IN_SEQ, 0);
    DebugLinkWriteReg(DL_OUT_SEQ, 0);
    const char magic[4] = {'P', 'I', 'C', 'O'};
    for (uint32_t i = 0; i < 4; i++)
        DebugLinkWriteReg(i, magic[i]);
    DebugLinkWriteReg(DL_ACTIVE, 1);
}

void SimCore::DebugLinkStop()
{
    if (mDebugLinkEnabled)
        DebugLinkWriteReg(DL_ACTIVE, 0);
    mDebugLinkEnabled = false;
    mDebugLinkTx.clear();
    mDebugLinkRx.clear();
}

void SimCore::DebugLinkWrite(const std::vector<uint8_t> &data)
{
    if (!mDebugLinkEnabled)
        DebugLinkStart();
    for (uint8_t b : data)
    {
        DebugLinkWriteReg(DL_PENDING, 1);
        mDebugLinkTx.push_back(b);
        if (mDebugLinkPresent)
        {
            mDebugLinkPresent = false;
            DebugLinkWriteReg(DL_IN_BYTE, mDebugLinkTx.front());
            DebugLinkWriteReg(DL_IN_SEQ, ++mDebugLinkInSeq);
        }
    }
}

std::vector<uint8_t> SimCore::DebugLinkRead(uint32_t maxBytes, uint32_t minBytes, uint64_t timeoutTicks)
{
    if (!mDebugLinkEnabled)
        DebugLinkStart();
    minBytes = std::min(minBytes, maxBytes);
    uint64_t elapsed = 0;
    while (mDebugLinkRx.size() < minBytes && elapsed < timeoutTicks)
    {
        TickResult result = Tick(256);
        elapsed += result.mTicksExecuted;
        if (result.mReason != TickStopReason::COMPLETED)
            break;
    }
    const size_t count = std::min<size_t>(maxBytes, mDebugLinkRx.size());
    std::vector<uint8_t> out(mDebugLinkRx.begin(), mDebugLinkRx.begin() + count);
    mDebugLinkRx.erase(mDebugLinkRx.begin(), mDebugLinkRx.begin() + count);
    return out;
}

// The PicoROM acts on an access to in_byte or out_area once it ends; the sim acts on the clock
// the V35 loads the datum, after the edge, so the read gets the value from before the change.
void SimCore::DebugLinkTick(bool romLoad, uint32_t addr)
{
    const bool start = romLoad && (!mDebugLinkPrevRead || addr != mDebugLinkPrevAddr);
    mDebugLinkPrevRead = romLoad;
    mDebugLinkPrevAddr = addr;
    if (!mDebugLinkEnabled || !start)
        return;

    const uint32_t rel = ((addr & DL_ROM_MASK) - mDebugLinkBase) & DL_ROM_MASK;
    if (rel >= 0x800 || (rel & 1))
        return;
    const uint32_t reg = rel >> 1;
    if (reg == DL_IN_BYTE && !mDebugLinkTx.empty())
    {
        mDebugLinkTx.pop_front();
        if (mDebugLinkTx.empty())
        {
            mDebugLinkPresent = true;
            DebugLinkWriteReg(DL_PENDING, 0);
        }
        else
        {
            DebugLinkWriteReg(DL_IN_BYTE, mDebugLinkTx.front());
            DebugLinkWriteReg(DL_IN_SEQ, ++mDebugLinkInSeq);
        }
    }
    else if (reg >= DL_OUT_AREA)
    {
        mDebugLinkRx.push_back((uint8_t)reg);
        DebugLinkWriteReg(DL_OUT_SEQ, ++mDebugLinkOutSeq);
    }
}

void SimCore::SetSdramLatency(int channel, int fixed, int jitter)
{
    mSDRAM->mExtraLatency[channel] = fixed;
    mSDRAM->mJitter[channel] = jitter;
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
