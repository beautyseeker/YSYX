# =============================================================================
# NPC 构建脚本（精简版）
# 用法: make -f Makefile.npc <target>
#
# 常用:
#   make -f Makefile.npc sim IMAGE=xxx.hex BATCH=1   # 编译并跑 NPC 仿真
#   make -f Makefile.npc wave                         # gtkwave 看波形
#   make -f Makefile.npc board MODULE=ALU             # NVBoard 上板
#   make -f Makefile.npc clean
# =============================================================================

.DEFAULT_GOAL := help

# ---------- 可配置 ----------
# 以本 Makefile 所在目录为工程根，避免空的 NPC_HOME 环境变量干扰
NPC_ROOT    := $(patsubst %/,%,$(dir $(abspath $(lastword $(MAKEFILE_LIST)))))

ARCHS = $(basename $(notdir $(shell ls $(AM_HOME)/scripts/*.mk)))
ifeq ($(filter $(ARCHS), $(ARCH)), )
  $(error Expected $$ARCH in {$(ARCHS)}, Got "$(ARCH)")
endif

ARCH_SPLIT = $(subst -, ,$(ARCH))
ISA        = $(word 1,$(ARCH_SPLIT))
PLATFORM   = $(word 2,$(ARCH_SPLIT))

# 仿真平台：
#   npc - 核 + 简易 Xbar/RAM/UART，快速验证正确性与核内性能（默认）
#   soc - 核接入 ysyxSoC，含 MROM/FLASH/PSRAM/SDRAM 等真实外设时序

IMAGE    ?=
CYCLES   ?= 0

# 运行选项（1 开 / 0 关）：
#   TRACE - dump VCD 波形到 $(IMAGE 去后缀).vcd，默认关闭
#   PERF  - 编入 RTL 性能计数器，结束时打印并保存到 $(IMAGE 去后缀).perf，默认开启
#   BATCH - 启动后直接运行，不进入 sdb 交互，默认开启
# 看门狗（仿真侧防跑飞，详见下方 SIM_ARGS）：
#   DOG - 连续多少拍没有指令退休就判定跑飞/卡死，默认 200000，0 关闭
#   CYCLES - 程序总周期上限，默认 0（不限制）
# 未设置或传空值（如 AM 转发的 TRACE=）都按默认值处理
override TRACE := $(if $(filter 1,$(TRACE)),1,0)
override PERF  := $(if $(filter 0,$(PERF)),0,1)
override BATCH := $(if $(filter 0,$(BATCH)),0,1)

VSRC_DIR    := $(NPC_ROOT)/vsrc/miniRV

ifeq ($(PLATFORM),SoC)
MODULE        := ysyxSoCFull
TOP           := ysyxSoCFull
VSRC_DIR      += $(NPC_ROOT)/../ysyxSoC/perip $(NPC_ROOT)/../ysyxSoC/build/
VSRCS_EXCLUDE := TopMiniRV.sv RAM.sv UART.sv Xbar.sv SimpleBus_if.sv
PLATFORM_VFLAGS := +define+PERF_SOC
PLATFORM_CFLAGS := -DPLATFORM_SOC
else
MODULE        := TopMiniRV
TOP           := TopMiniRV
VSRCS_EXCLUDE := SimpleBus_if.sv
PLATFORM_VFLAGS :=
PLATFORM_CFLAGS := -DPLATFORM_NPC
endif
# 带值的宏给 str(ISA-PLATFORM) 展开；PLATFORM_NPC / PLATFORM_SOC 只给 #if defined
PLATFORM_CFLAGS += -DISA=$(ISA) -DPLATFORM=$(PLATFORM)

# TRACE / PERF 改变编译结果，不同组合各用一套目录，切换时不会误用旧二进制
BUILD_VARIANT := $(if $(filter 1,$(TRACE)),-trace,)$(if $(filter 0,$(PERF)),-noperf,)
BUILD_DIR ?= $(NPC_ROOT)/build/$(PLATFORM)$(BUILD_VARIANT)
OBJ_DIR   ?= $(BUILD_DIR)/obj
IMAGE_STEM = $(basename $(IMAGE))
VCD_FILE  ?= $(if $(IMAGE),$(IMAGE_STEM).vcd,$(BUILD_DIR)/$(TOP).vcd)
PERF_FILE ?= $(IMAGE_STEM).perf

SIM_DIR     := $(NPC_ROOT)/../simenv
CONSTR_DIR  := $(NPC_ROOT)/constr
CSRC_DIR    := $(NPC_ROOT)/csrc

SIM_BIN     := $(BUILD_DIR)/sim_$(MODULE)
BOARD_BIN   := $(BUILD_DIR)/board_$(MODULE)

VERILATOR   ?= verilator
GTKWAVE     ?= gtkwave

# ---------- 公共 RTL ----------
# soc 平台排除 NPC 仿真壳及其本地外设（SoC 已提供存储器/UART）
PKG_SV := $(wildcard $(NPC_ROOT)/include/defs_pkg.sv)
VSRCS_RAW := $(PKG_SV) $(shell find $(VSRC_DIR) -name '*.sv' -o -name '*.v' 2>/dev/null | sort)
VSRCS := $(filter-out $(addprefix %/,$(VSRCS_EXCLUDE)),$(VSRCS_RAW))

# ---------- Verilator 公共选项 ----------
# Verilog `include 必须用 Verilator 的 -I，不能只写在 -CFLAGS 里
VERILATOR_FLAGS = -MMD --build -cc -sv \
	-I$(NPC_ROOT)/include \
	-I$(NPC_ROOT)/../ysyxSoC/perip/uart16550/rtl \
	-I$(NPC_ROOT)/../ysyxSoC/perip/spi/rtl \
	-O3 --x-assign fast --x-initial fast \
	--timescale 1ns/1ns \
	--no-timing \
	--autoflush \
	--top-module $(TOP) \
	--Mdir $(OBJ_DIR)/$(MODULE) \
	$(PLATFORM_VFLAGS)

# 波形：make TRACE=1 开启 --trace（注意磁盘；默认关闭以免 VCD 撑爆）
VERILATOR_FLAGS += $(if $(filter 1,$(TRACE)),--trace,)
VERILATOR_FLAGS += $(if $(filter 1,$(PERF)),+define+PERF,)

# 仿真程序运行所依赖的头文件目录（源码已抽到 ysyx-workbench/simenv/）
INC_PATH  := $(NPC_ROOT)/../simenv/include
INC_PATH  += $(NEMU_HOME)/include/generated
INC_PATH  += $(NVBOARD_HOME)/usr/include
INCFLAGS  := $(addprefix -I,$(INC_PATH))

CXXFLAGS_COMMON := $(INCFLAGS) \
	-I$(OBJ_DIR)/$(MODULE) \
	-DTOP_NAME=V$(TOP) \
	-DTOP_HEADER=V$(TOP).h \
	-DTOP_ROOT_HEADER=V$(TOP)___024root.h \
	$(PLATFORM_CFLAGS) \
	$(if $(filter 1,$(TRACE)),-DCONFIG_WAVE,)  \
	$(if $(filter 1,$(PERF)),-DCONFIG_PERF,)  \
	-g

# ysyx 提交追踪（保留，勿删 sim 里的 git_commit）
-include $(NPC_ROOT)/../Makefile

# =============================================================================
# NVBoard 上板相关配置
# =============================================================================

include $(NVBOARD_HOME)/scripts/nvboard.mk

NXDC        := $(CONSTR_DIR)/$(MODULE).nxdc
AUTO_BIND   := $(BUILD_DIR)/$(TOP)_auto_bind.cpp
BOARD_MAIN  := $(wildcard $(CSRC_DIR)/$(MODULE).cpp)
BOARD_SRCS  := $(BOARD_MAIN) $(AUTO_BIND)

# CXXFLAGS / LDFLAGS 由 nvboard.mk 注入 SDL2 等
$(AUTO_BIND): $(NXDC)
	@mkdir -p $(dir $@)
	python3 $(NVBOARD_HOME)/scripts/auto_pin_bind.py $< $@

# =============================================================================
# 仿真程序构建列表
# =============================================================================
SIM_MAIN   := $(SIM_DIR)/sim_main.cpp
SIM_SRCS := $(shell find $(SIM_DIR)/src -name '*.cpp' -o -name '*.c' 2>/dev/null | sort)
SIM_SRCS := $(filter-out %/npc_sim_main.cpp $(SIM_DIR)/src/platform/%,$(SIM_SRCS))
SIM_SRCS += $(SIM_DIR)/src/platform/$(PLATFORM).cpp
LDFLAGS_SIM := -lcapstone -lreadline -lhistory -ldl

# NVBoard 只接在 SoC 的 GPIO/PS2/VGA 上
ifeq ($(PLATFORM),SoC)
SIM_SRCS    += $(AUTO_BIND) $(NVBOARD_ARCHIVE)
LDFLAGS_SIM += $(LDFLAGS)
endif

$(SIM_BIN): $(VSRCS) $(SIM_MAIN) $(SIM_SRCS)
	@mkdir -p $(OBJ_DIR)/$(MODULE) $(dir $@)
	$(VERILATOR) $(VERILATOR_FLAGS) \
		--exe $(SIM_MAIN) $(SIM_SRCS) \
		$(addprefix -CFLAGS ,$(CXXFLAGS_COMMON)) \
		$(addprefix -LDFLAGS ,$(LDFLAGS_SIM)) \
		-o $(abspath $@) \
		$(VSRCS)
	@echo "[OK] sim binary -> $@"

.PHONY: sim run

# =============================================================================
# 仿真程序启动参数
# =============================================================================
DIFF_SO  ?=
# 看门狗（仿真侧防跑飞）：
#   DOG=N  连续 N 拍没有指令退休就判定跑飞/卡死，0 = 关闭（默认 200000 拍）
#   CYCLES=N 程序总周期上限，0 = 不限制（默认 0）
# 这两个 KEY=value 必须排在 IMAGE 之前，否则会被仿真器当成镜像路径
SIM_ARGS  = $(if $(DOG),DOG=$(DOG),)
SIM_ARGS += $(if $(CYCLES),CYCLES=$(CYCLES),)
SIM_ARGS += $(IMAGE)
SIM_ARGS += $(if $(DIFF_SO),$(if $(wildcard $(DIFF_SO)),--diff=$(DIFF_SO),),)
SIM_ARGS += $(if $(filter 1,$(BATCH)),--batch,)
# npc 平台 RAM 在 AR/AW 握手后额外等待的周期数（默认 0）
SIM_ARGS += $(if $(MEM_LATENCY),+mem_latency=$(MEM_LATENCY),)

sim run: $(SIM_BIN)
	$(call git_commit,"sim RTL")
	@test -n "$(IMAGE)" || (echo "ERROR: set IMAGE=path/to/image.bin"; exit 1)
	VCD_FILE=$(VCD_FILE) PERF_FILE=$(PERF_FILE) $(abspath $(SIM_BIN)) $(SIM_ARGS)

# =============================================================================
# 波形
# =============================================================================
.PHONY: wave show
wave show:
	@test -f "$(VCD_FILE)" || (echo "ERROR: no wave file: $(VCD_FILE)"; exit 1)
	$(GTKWAVE) $(VCD_FILE)

# =============================================================================
# 杂项
# =============================================================================
.PHONY: clean help
clean:
	rm -rf $(BUILD_DIR)

help:
	@echo "NPC Makefile.npc targets:"
	@echo "  sim/run   IMAGE=<bin> [PLATFORM=npc|soc] [TRACE=0|1] [PERF=1|0] [BATCH=1|0] [MEM_LATENCY=N]"
	@echo "  wave      IMAGE=<bin> | VCD_FILE=path   # gtkwave"
	@echo "  board     MODULE=<name> CATEGORY=digital"
	@echo "  clean"
	@echo ""
	@echo "Examples:"
	@echo "  make -f Makefile.npc sim IMAGE=../am-kernels/tests/cpu-tests/build/dummy-riscv32e-npc.hex BATCH=1"
	@echo "  make -f Makefile.npc wave"
	@echo "  make -f Makefile.npc board MODULE=prioty8_3_encoder CATEGORY=digital"
