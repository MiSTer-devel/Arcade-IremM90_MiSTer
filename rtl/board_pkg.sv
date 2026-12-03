//============================================================================
//  Irem M90 for MiSTer FPGA - Common definitions
//
//  Copyright (C) 2023 Martin Donlon
//
//  This program is free software; you can redistribute it and/or modify it
//  under the terms of the GNU General Public License as published by the Free
//  Software Foundation; either version 2 of the License, or (at your option)
//  any later version.
//
//  This program is distributed in the hope that it will be useful, but WITHOUT
//  ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
//  FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License for
//  more details.
//
//  You should have received a copy of the GNU General Public License along
//  with this program; if not, write to the Free Software Foundation, Inc.,
//  51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
//============================================================================

package board_pkg;

    typedef struct packed {
        bit [24:0] base_addr;
        bit reorder_64;
        bit [4:0] bram_cs;
    } region_t;

    parameter region_t REGION_CPU_ROM       = '{ base_addr:'h000_0000, reorder_64:0, bram_cs:5'b00000 };
    parameter region_t REGION_CPU_RAM       = '{ base_addr:'h010_0000, reorder_64:0, bram_cs:5'b00000 };
    parameter region_t REGION_SOUND_SAMPLES = '{ base_addr:'h020_0000, reorder_64:0, bram_cs:5'b00000 };
    parameter region_t REGION_GFX           = '{ base_addr:'h040_0000, reorder_64:1, bram_cs:5'b00000 };
    parameter region_t REGION_CRYPT         = '{ base_addr:'h000_0000, reorder_64:0, bram_cs:5'b00001 };
    parameter region_t REGION_SOUND_CPU     = '{ base_addr:'h000_0000, reorder_64:0, bram_cs:5'b00010 };

    parameter region_t LOAD_REGIONS[5] = '{
        REGION_CPU_ROM,
        REGION_GFX,
        REGION_SOUND_CPU,
        REGION_SOUND_SAMPLES,
        REGION_CRYPT
    };

    typedef struct packed {
        bit secure;
        bit unused1;
        bit m99;
        bit rom_2mbit;
        bit [3:0] bank_mask;
    } board_cfg_t;

    // Savestate section indices (ssbus chunk ids, docs/savestates.md)
    parameter int SSIDX_GLOBAL      = 0;   // m90.sv: bank select, the CE debt, the pause point
    parameter int SSIDX_WORK_RAM_L  = 1;   // 32K x 8 CPU work RAM, even bytes
    parameter int SSIDX_WORK_RAM_H  = 2;   // odd bytes
    parameter int SSIDX_V35         = 3;   // the V35's state port, words 000h-117h
    parameter int SSIDX_VRAM        = 4;   // 32K x 16 GA25 VRAM
    parameter int SSIDX_PALRAM      = 5;   // 2K x 16 palette RAM
    parameter int SSIDX_GA25_REGS   = 6;   // GA25 scroll and control registers
    // the Z80 before its RAM: a write it holds through the pause rewrites the saved byte
    parameter int SSIDX_Z80         = 7;   // tv80_auto_ss via auto_save_adaptor2
    parameter int SSIDX_JT51        = 8;   // jt51_auto_ss via auto_save_adaptor2
    parameter int SSIDX_SOUND_RAM   = 9;   // 64K x 8 Z80 program and work RAM
    parameter int SSIDX_SOUND_REGS  = 10;  // sound latch, NMI timer, sample player
    parameter int SSIDX_VERSION     = 11;  // build stamp
    parameter int SSIDX_COUNT       = 12;

    // DDR window for savestate slots: 4 slots x 4MB from this base
    // (save_state_data uses index * 0x400000, length 0x400000)
    parameter bit [31:0] SS_DDR_BASE = 32'h3E00_0000;
endpackage