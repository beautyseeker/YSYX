# =============================================================================
# 仿真平台构建脚本
#   npc - 核 + 简易 Xbar/RAM/UART，快速验证核正确性与核内性能（默认）
#   soc - 核接入 ysyxSoC总线桥，含 MROM/UART/FLASH/PSRAM/SDRAM 等真实外设时序
# =============================================================================

.DEFAULT_GOAL := help

ARCHS = $(basename $(notdir $(shell ls $(AM_HOME)/scripts/*.mk)))
ifeq ($(filter $(ARCHS), $(ARCH)), )
  $(error Expected $$ARCH in {$(ARCHS)}, Got "$(ARCH)")
endif

ARCH_SPLIT = $(subst -, ,$(ARCH))
ISA        = $(word 1,$(ARCH_SPLIT))
PLATFORM   = $(word 2,$(ARCH_SPLIT))

IMAGE    ?=
CYCLES   ?= 0

override TRACE := $(if $(filter 1,$(TRACE)),1,0)
override PERF  := $(if $(filter 0,$(PERF)),0,1)
override BATCH := $(if $(filter 0,$(BATCH)),0,1)

# 仿真器功能开关（0/1）：默认值与语义见 simenv/include/BuildConfig.h
#   make ITRACE=1 MTRACE=1 ... ；RT_CHECK=0 关掉运行期自检
ITRACE     ?= 1
MTRACE     ?= 0
DTRACE     ?= 0
FTRACE     ?= 0
DIFFTEST   ?= 0
WATCHPOINT ?= 0
EXPR_TEST  ?= 0
RT_CHECK   ?= 1
# 未设置或传空值都按默认值处理（同上面的 TRACE/PERF/BATCH）
override ITRACE     := $(if $(filter 1,$(ITRACE)),1,0)
override MTRACE     := $(if $(filter 1,$(MTRACE)),1,0)
override DTRACE     := $(if $(filter 1,$(DTRACE)),1,0)
override FTRACE     := $(if $(filter 1,$(FTRACE)),1,0)
override DIFFTEST   := $(if $(filter 1,$(DIFFTEST)),1,0)
override WATCHPOINT := $(if $(filter 1,$(WATCHPOINT)),1,0)
override EXPR_TEST  := $(if $(filter 1,$(EXPR_TEST)),1,0)
override RT_CHECK   := $(if $(filter 0,$(RT_CHECK)),0,1)

# trace 环容量（记录条数，决策 #6）：编译期参数；改了就换一套产物目录，不会误用旧二进制
TRACE_RING ?= 1024

# 逐个 -D 给 C++（显式 0/1；配合 -Wundef，开关漏配会当场报错而不是静默失效）
FEATURE_CFLAGS := -DSIM_ITRACE=$(ITRACE) -DSIM_MTRACE=$(MTRACE) -DSIM_DTRACE=$(DTRACE) \
                  -DSIM_FTRACE=$(FTRACE) -DSIM_DIFFTEST=$(DIFFTEST) \
                  -DSIM_WATCHPOINT=$(WATCHPOINT) -DSIM_EXPR_TEST=$(EXPR_TEST) \
                  -DSIM_RT_CHECK=$(RT_CHECK) -DTRACE_RING=$(TRACE_RING)

V_ITRACE := $(if $(filter 1,$(ITRACE)),-itrace,)
V_MTRACE := $(if $(filter 1,$(MTRACE)),-mtrace,)
V_DTRACE := $(if $(filter 1,$(DTRACE)),-dtrace,)
V_FTRACE := $(if $(filter 1,$(FTRACE)),-ftrace,)
V_DIFF   := $(if $(filter 1,$(DIFFTEST)),-diff,)
V_WP     := $(if $(filter 1,$(WATCHPOINT)),-wp,)
V_EXPR   := $(if $(filter 1,$(EXPR_TEST)),-exprtest,)
V_NORT   := $(if $(filter 0,$(RT_CHECK)),-nort,)
# 默认容量 1024 不加后缀，保持老目录名；只有显式改成别的值才分目录
V_RING   := $(if $(filter $(TRACE_RING),1024),,-ring$(TRACE_RING))
FEATURE_VARIANT := $(V_ITRACE)$(V_MTRACE)$(V_DTRACE)$(V_FTRACE)$(V_DIFF)$(V_WP)$(V_EXPR)$(V_NORT)$(V_RING)

VSRC_DIR    := $(NPC_HOME)/vsrc/core

INC_PATH  := $(SIM_HOME)/include
INC_PATH  += $(NVBOARD_HOME)/usr/include


ifeq ($(PLATFORM),SoC)
MODULE        := ysyxSoCFull
TOP           := ysyxSoCFull
VSRC_DIR      += $(SOC_HOME)/perip $(SOC_HOME)/build/
VSRCS_EXCLUDE := TopNPC.sv RAM.sv UART.sv Xbar.sv SimpleBus_if.sv
PLATFORM_VFLAGS := +define+PERF_SOC
PLATFORM_CFLAGS := -DPLATFORM_SOC
# `include "spi_defines.v" / "uart_defines.v" 与 RTL 同目录，Verilator 不会自动搜源文件所在目录
INC_PATH        += $(SOC_HOME)/perip/spi/rtl $(SOC_HOME)/perip/uart16550/rtl
else
MODULE        := TopNPC
TOP           := TopNPC
VSRCS_EXCLUDE := SimpleBus_if.sv
PLATFORM_VFLAGS :=
PLATFORM_CFLAGS := -DPLATFORM_NPC
INC_PATH        += $(NPC_HOME)/include
endif
# 带值的宏给 str(ISA-PLATFORM) 展开；PLATFORM_NPC / PLATFORM_SOC 只给 #if defined
PLATFORM_CFLAGS += -DISA=$(ISA) -DPLATFORM=$(PLATFORM)
INCFLAGS  := $(addprefix -I,$(INC_PATH))

# TRACE / PERF / 功能开关改变编译结果，不同组合各用一套目录，切换时不会误用旧二进制
BUILD_VARIANT := $(if $(filter 1,$(TRACE)),-trace,)$(if $(filter 0,$(PERF)),-noperf,)$(FEATURE_VARIANT)
BUILD_DIR ?= $(SIM_HOME)/build/$(PLATFORM)$(BUILD_VARIANT)
OBJ_DIR   ?= $(BUILD_DIR)/obj

# 防呆：BUILD_DIR 会被当成**目标名/目录名**用，值里一旦混进空格（比如 BUILD_VARIANT/FEATURE_VARIANT
# 用了 "\"+换行 或 +=），make 就认不出目标 → 一路"无需做任何事" → **静默跳过重建**（跑的还是旧
# 二进制，踩过一次）。宁可在解析期直接报错：
sim_empty :=
sim_space := $(sim_empty) $(sim_empty)
ifeq ($(strip $(BUILD_DIR)),)
$(error BUILD_DIR 为空："[$(BUILD_DIR)]" —— 检查 NPC_HOME / PLATFORM / BUILD_VARIANT)
endif
ifneq ($(BUILD_DIR),$(subst $(sim_space),,$(BUILD_DIR)))
$(error BUILD_DIR 里含空格："[$(BUILD_DIR)]" —— 检查 FEATURE_VARIANT/BUILD_VARIANT 是否用了 "\"+换行 或 +=)
endif
IMAGE_STEM = $(basename $(IMAGE))
VCD_FILE  ?= $(if $(IMAGE),$(IMAGE_STEM).vcd,$(BUILD_DIR)/$(TOP).vcd)
PERF_FILE ?= $(IMAGE_STEM).perf

SIM_BIN     := $(BUILD_DIR)/sim_$(MODULE)

VERILATOR   ?= verilator
GTKWAVE     ?= gtkwave

# ---------- 公共 RTL ----------
# soc 平台排除 NPC 仿真壳及其本地外设（SoC 已提供存储器/UART）
PKG_SV := $(wildcard $(SIM_HOME)/include/defs_pkg.sv)
VSRCS_RAW := $(PKG_SV) $(shell find $(VSRC_DIR) -name '*.sv' -o -name '*.v' 2>/dev/null | sort)
VSRCS := $(filter-out $(addprefix %/,$(VSRCS_EXCLUDE)),$(VSRCS_RAW))

# ---------- Verilator 公共选项 ----------
# Verilog `include 必须用 Verilator 的 -I，不能只写在 -CFLAGS 里
# 这里只做 verilation，不带 --build。C++ 编译交给生成的 V$(TOP).mk，
# 改仿真 .cpp / 头文件不会重跑 RTL 前端。
# 模型总语句数超过 --output-split 时，Verilator 会按文件编译（SoC 会）；
# 小于该阈值时仍并成 __ALL.cpp（npc 核很小，属于这种）。
VERILATOR_FLAGS = -MMD -cc -sv \
	--output-split 20000 \
	$(INCFLAGS) \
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

CXXFLAGS_COMMON := $(INCFLAGS) \
	-I$(OBJ_DIR)/$(MODULE) \
	-DTOP_NAME=V$(TOP) \
	-DTOP_HEADER=V$(TOP).h \
	-DTOP_ROOT_HEADER=V$(TOP)___024root.h \
	$(PLATFORM_CFLAGS) \
	-DSIM_WAVE=$(TRACE) \
	-DSIM_PERF=$(PERF) \
	$(FEATURE_CFLAGS) \
	-DSIM_BIN_DIR=\\\"$(BUILD_DIR)\\\" \
	-Wundef \
	-g

# ysyx 提交追踪（保留，勿删 sim 里的 git_commit）
-include $(NPC_HOME)/../Makefile

# =============================================================================
# NVBoard 上板相关配置
# =============================================================================

include $(NVBOARD_HOME)/scripts/nvboard.mk

NXDC        := $(SIM_HOME)/$(MODULE).nxdc
AUTO_BIND   := $(BUILD_DIR)/$(TOP)_auto_bind.cpp

# CXXFLAGS / LDFLAGS 由 nvboard.mk 注入 SDL2 等
$(AUTO_BIND): $(NXDC)
	@mkdir -p $(dir $@)
	python3 $(NVBOARD_HOME)/scripts/auto_pin_bind.py $< $@

# =============================================================================
# 仿真程序构建列表
# =============================================================================
SIM_MAIN   := $(SIM_HOME)/sim_main.cpp
SIM_SRCS := $(shell find $(SIM_HOME)/src -name '*.cpp' -o -name '*.c' 2>/dev/null | sort)
SIM_SRCS := $(filter-out $(SIM_HOME)/src/platform/%,$(SIM_SRCS))
SIM_SRCS += $(SIM_HOME)/src/platform/$(PLATFORM).cpp
# 头文件也要进依赖：否则改了 simenv/include/*.h（如 BuildConfig.h）会被"已是最新"放过，
SIM_HDRS := $(shell find $(SIM_HOME)/include -name '*.h' -o -name '*.hpp' 2>/dev/null | sort)
LDFLAGS_SIM := -lcapstone -lreadline -lhistory -ldl

# NVBoard 只接在 SoC 的 GPIO/PS2/VGA 上
ifeq ($(PLATFORM),SoC)
SIM_SRCS    += $(AUTO_BIND) $(NVBOARD_ARCHIVE)
LDFLAGS_SIM += $(LDFLAGS)
endif

VK_DIR         := $(OBJ_DIR)/$(MODULE)
VK_MK          := $(VK_DIR)/V$(TOP).mk
VERILATE_STAMP := $(VK_DIR)/verilate.stamp
# 只记录“会改变 verilator 命令行”的内容。源文件内容变了不改这份清单，
# 因此改 .cpp 不会让 stamp 过期；改开关、增删源文件才会重新 verilation。
$(VK_DIR)/verilate.inputs: $(SIM_HOME)/Makefile $(SIM_MAIN) $(SIM_SRCS)
	@mkdir -p $(dir $@)
	@printf '%s\n' \
		'$(VERILATOR_FLAGS)' \
		'$(CXXFLAGS_COMMON)' \
		'$(LDFLAGS_SIM)' \
		$(SIM_MAIN) $(SIM_SRCS) > $@.tmp
	@if cmp -s $@.tmp $@; then rm -f $@.tmp; else mv $@.tmp $@; fi

# RTL 内容变化，或上面的清单变化，才重新生成 C++ 模型
$(VERILATE_STAMP): $(VSRCS) $(VK_DIR)/verilate.inputs
	@mkdir -p $(VK_DIR) $(dir $(SIM_BIN))
	$(VERILATOR) $(VERILATOR_FLAGS) \
		--exe $(SIM_MAIN) $(SIM_SRCS) \
		$(addprefix -CFLAGS ,$(CXXFLAGS_COMMON)) \
		$(addprefix -LDFLAGS ,$(LDFLAGS_SIM)) \
		-o $(abspath $(SIM_BIN)) \
		$(VSRCS)
	@touch $@

# 仿真 .cpp / 头文件变化只进这一步：V$(TOP).mk 里每个 .cpp 一条规则，并 -MMD
$(SIM_BIN): $(VERILATE_STAMP) $(SIM_MAIN) $(SIM_SRCS) $(SIM_HDRS)
	+$(MAKE) -C $(VK_DIR) -f $(notdir $(VK_MK)) -j$$(nproc)
	@touch $@
	@echo "[OK] sim binary -> $@"

.PHONY: sim run

# =============================================================================
# 仿真程序启动参数
# =============================================================================
DIFF_SO  ?= $(NEMU_HOME)/build/riscv32-nemu-interpreter-so
SIM_ARGS  = $(if $(STALL),STALL=$(STALL),)
SIM_ARGS += $(if $(CYCLES),CYCLES=$(CYCLES),)
SIM_ARGS += $(IMAGE)
SIM_ARGS += $(if $(DIFF_SO),$(if $(wildcard $(DIFF_SO)),--diff=$(DIFF_SO),),)
SIM_ARGS += $(if $(filter 1,$(BATCH)),--batch,)
# npc 平台 RAM 在 AR/AW 握手后额外等待的周期数 模拟访存延迟（默认 0）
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
