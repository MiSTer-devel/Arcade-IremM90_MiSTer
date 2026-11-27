# Homebrew test ROMs for the M90 core, built from the m107_testbed m90 branch's runtime.
# `make` builds every program; `make TARGET=<name>` one of them. Each is
# build/<name>/cpu.bin and build/<name>/testrom.mra; the MRA takes the CPU program from
# cpu.bin and the graphics and sound ROMs from dynablst.zip.
#   hello   HELLO WORLD
#   timing  CPU, memory, palette and GA25 throughput per frame, timed from vblank and TM0/TM1
# `make picorom [TARGET=<name>]` uploads a program (default timing) to the PicoROMs in the board's
# CPU ROM sockets, cpu_l0 (even bytes) and cpu_h0 (odd bytes).
CC = ia16-elf-gcc
OBJCOPY = ia16-elf-objcopy

TARGETS = hello timing
TARGET ?= timing
PICOROM_TARGET = timing

ifeq ($(TARGET),hello)
C_SRCS = hello.c playfield.c
ASM_SRCS = entry.S
else ifeq ($(TARGET),timing)
C_SRCS = timing.c playfield.c debug_link.c
ASM_SRCS = entry.S tests.S
endif

BUILD_DIR = build/$(TARGET)
OBJS = $(addprefix $(BUILD_DIR)/, $(C_SRCS:c=o) $(ASM_SRCS:S=o))
GLOBAL_DEPS = Makefile

CFLAGS = -march=v30 -mcmodel=small -ffreestanding -O2 -DM90=1
LIBS = -lgcc
LDFLAGS = $(CFLAGS) -static -nostdlib

ifeq ($(TARGET),)
all:
	@for t in $(TARGETS); do $(MAKE) --no-print-directory TARGET=$$t || exit 1; done

picorom:
	@$(MAKE) --no-print-directory TARGET=$(PICOROM_TARGET) picorom
else
all: $(BUILD_DIR)/cpu.bin $(BUILD_DIR)/testrom.mra $(BUILD_DIR)/bbm-p0.ic65 $(BUILD_DIR)/bbm-p1.ic62

picorom: $(BUILD_DIR)/bbm-p0.ic65 $(BUILD_DIR)/bbm-p1.ic62
	picorom reset cpu_l0 low
	picorom upload cpu_l0 $(BUILD_DIR)/bbm-p0.ic65 1MBit
	picorom upload cpu_h0 $(BUILD_DIR)/bbm-p1.ic62 1MBit
	picorom reset cpu_l0 z
endif

# the board's CPU ROMs: the even bytes (low) and the odd bytes (high), 128K each
$(BUILD_DIR)/bbm-p0.ic65: $(BUILD_DIR)/cpu.bin bin/split_rom.py
	bin/split_rom.py $@ $< 2 0 0x20000

$(BUILD_DIR)/bbm-p1.ic62: $(BUILD_DIR)/cpu.bin bin/split_rom.py
	bin/split_rom.py $@ $< 2 1 0x20000

# .data is linked to run from RAM at A0000h; entry.S copies it from offset 10000h of the ROM
$(BUILD_DIR)/cpu.bin: $(BUILD_DIR)/cpu.elf
	$(OBJCOPY) -O binary --change-section-lma .data=0x10000 $< $@

$(BUILD_DIR)/testrom.mra: testrom.mra | $(BUILD_DIR)
	cp $< $@

$(BUILD_DIR)/%.o: src/%.c $(GLOBAL_DEPS) | $(BUILD_DIR)
	@echo $@
	@$(CC) -MMD -o $@ $(CFLAGS) -c $<

$(BUILD_DIR)/%.o: src/%.S $(GLOBAL_DEPS) | $(BUILD_DIR)
	@echo $@
	@$(CC) -MMD -o $@ $(CFLAGS) -c $<

$(BUILD_DIR)/cpu.elf: $(OBJS) linker/testrom.ld
	@echo $@
	@$(CC) -T linker/testrom.ld -o $@ $(LDFLAGS) $(OBJS) $(LIBS)
	ia16-elf-objdump -d -M i8086,intel,intel-mnemonic $@ > $(BUILD_DIR)/cpu.asm

$(BUILD_DIR):
	mkdir -p $@

clean:
	rm -rf build

.PHONY: all clean picorom

-include $(OBJS:o=d)
