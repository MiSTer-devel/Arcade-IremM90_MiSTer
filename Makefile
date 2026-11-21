# Quartus: on macOS the compile runs in an Apple container (scripts/quartus-build.sh;
# one-time setup: container system start; QUARTUS_ACCEPT_EULA=1 make quartus-setup).
# QUARTUS_MODE=native runs $(QUARTUS_DIR)/quartus_sh directly.
QUARTUS_DIR = C:/intelFPGA_lite/17.0/quartus/bin64
ifeq ($(shell uname -s),Darwin)
QUARTUS_MODE ?= apple
else
QUARTUS_MODE ?= native
endif
PROJECT = Arcade-IremM90
CONFIG = Arcade-IremM90-Fast
MISTER = root@mister-dev
OUTDIR = output_files

FAST_RBF = $(OUTDIR)/$(CONFIG).rbf

rwildcard=$(foreach d,$(wildcard $(1:=/*)),$(call rwildcard,$d,$2) $(filter $(subst *,%,$2),$d))

SRCS = \
	$(call rwildcard,sys,*.v *.sv *.vhd *.vhdl *.qip *.sdc) \
	$(call rwildcard,rtl,*.v *.sv *.vhd *.vhdl *.qip *.sdc) \
	$(wildcard *.sdc *.v *.sv *.vhd *.vhdl *.qip)

all: run

ifeq ($(QUARTUS_MODE),native)
compile = $(QUARTUS_DIR)/quartus_sh --flow compile $(PROJECT) -c $(1)
else
compile = scripts/quartus-build.sh $(QUARTUS_MODE) $(PROJECT) $(1)
endif

$(OUTDIR)/Arcade-IremM90-Fast.rbf: $(SRCS)
	$(call compile,Arcade-IremM90-Fast)

$(OUTDIR)/Arcade-IremM90.rbf: $(SRCS)
	$(call compile,Arcade-IremM90)

quartus-setup:
	scripts/quartus-setup.sh

deploy.done: $(FAST_RBF) releases/m90.mra
	scp $(FAST_RBF) $(MISTER):/media/fat/_Arcade/cores/IremM90.rbf
	scp releases/m90.mra $(MISTER):/media/fat/_Arcade/m90.mra
	echo done > deploy.done

deploy: deploy.done

run: deploy.done 
	ssh $(MISTER) "echo load_core _Arcade/m90.mra > /dev/MiSTer_cmd"

fast: $(OUTDIR)/Arcade-IremM90-Fast.rbf
release: $(OUTDIR)/Arcade-IremM90.rbf

.PHONY: all run deploy release fast quartus-setup