#include "imgui_wrap.h"
#include "sim_core.h"
#include "sim_hierarchy.h"
#include "M90.h"
#include "M90___024root.h"
#include "M90__Syms.h"

#ifdef HAVE_CAPSTONE
#include <capstone/capstone.h>
#endif

// V35 CPU window: registers from the CPU's verilator-public state
// (rtl/V35/v35.sv), with disassembly of upcoming instructions when capstone is
// available.  Registers are shown with their x86 names (AW=AX, IX=SI, PS=CS,
// DS1=ES, DS0=DS, ...) to match capstone's output.
//
// The games run with V35 opcode encryption ("secure" mode, board_cfg.secure),
// so capstone sees the encrypted opcode bytes as stored in ROM: treat the
// disassembly as approximate for those titles.

class V35Window : public Window
{
  public:
    V35Window() : Window("V35")
    {
#ifdef HAVE_CAPSTONE
        mCapstoneOk = cs_open(CS_ARCH_X86, CS_MODE_16, &mCapstone) == CS_ERR_OK;
#endif
    }

    ~V35Window()
    {
#ifdef HAVE_CAPSTONE
        if (mCapstoneOk)
            cs_close(&mCapstone);
#endif
    }

    void Init() override
    {
    }

    void Draw() override
    {
        if (!gSimCore.mTop)
            return;

        const auto &v35 = gSimCore.mTop->rootp->vlSymsp->TOP__sim_top__m90_inst__v35;
        const uint16_t ax = v35.reg_aw, cx = v35.reg_cw, dx = v35.reg_dw, bx = v35.reg_bw;
        const uint16_t sp = v35.reg_sp, bp = v35.reg_bp, si = v35.reg_ix, di = v35.reg_iy;
        const uint16_t es = v35.reg_ds1, cs = v35.reg_ps, ss = v35.reg_ss, ds = v35.reg_ds0;
        const uint16_t ip = v35.cur_pc, psw = v35.reg_psw;
        const uint32_t linear = gSimCore.GetCpuLinearPc();

        ImGui::Text("AX %04X  BX %04X  CX %04X  DX %04X", ax, bx, cx, dx);
        ImGui::Text("SP %04X  BP %04X  SI %04X  DI %04X", sp, bp, si, di);
        ImGui::Text("CS %04X  DS %04X  ES %04X  SS %04X", cs, ds, es, ss);
        ImGui::Text("IP %04X  (CS:IP linear %05X)", ip, linear);
        ImGui::Text("PSW %04X  %c%c%c%c%c%c%c%c%c", psw,
                    (psw & 0x0800) ? 'O' : '-', (psw & 0x0400) ? 'D' : '-',
                    (psw & 0x0200) ? 'I' : '-', (psw & 0x0100) ? 'T' : '-',
                    (psw & 0x0080) ? 'S' : '-', (psw & 0x0040) ? 'Z' : '-',
                    (psw & 0x0010) ? 'A' : '-', (psw & 0x0004) ? 'P' : '-',
                    (psw & 0x0001) ? 'C' : '-');

        ImGui::Separator();

#ifdef HAVE_CAPSTONE
        if (mCapstoneOk)
        {
            // Disassemble a window of code at the current linear address
            // (rtl/pal.sv): 0xA0000-0xAFFFF is work RAM, everything else
            // outside the GA25/palette windows is CPU ROM.  The 0x80000 bank
            // window is shown unbanked.
            uint8_t code[64];
            MemoryRegion region = MemoryRegion::CPU_ROM;
            uint32_t offset = linear & 0x7FFFF;
            if ((linear & 0xF0000) == 0xA0000)
            {
                region = MemoryRegion::WORK_RAM;
                offset = linear & 0xFFFF;
            }
            gSimCore.Memory(region).Read(offset, sizeof(code), code);

            cs_insn *insn = nullptr;
            size_t count = cs_disasm(mCapstone, code, sizeof(code), linear, 8, &insn);
            for (size_t i = 0; i < count; i++)
            {
                ImGui::Text("%05X  %-10s %s", (uint32_t)insn[i].address, insn[i].mnemonic, insn[i].op_str);
            }
            if (insn)
                cs_free(insn, count);
            if (count == 0)
            {
                ImGui::TextUnformatted("(disassembly unavailable)");
            }
        }
        else
        {
            ImGui::TextUnformatted("capstone init failed");
        }
#else
        ImGui::TextUnformatted("built without capstone - no disassembly");
#endif
    }

  private:
#ifdef HAVE_CAPSTONE
    csh mCapstone = 0;
    bool mCapstoneOk = false;
#endif
};

V35Window gV35Window;
