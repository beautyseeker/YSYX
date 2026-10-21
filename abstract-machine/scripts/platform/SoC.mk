# ************ SoC平台镜像构建脚本 **************** #

AM_SRCS := $(shell find $(AM_HOME)/am/src/riscv/SoC -type f \( -name "*.c" -o -name "*.S" \))

# 将绝对路径裁剪为相对路径 (保持你原有的 patsubst 逻辑)
AM_SRCS := $(patsubst $(AM_HOME)/am/src/%,%,$(AM_SRCS))

CFLAGS    += -fdata-sections -ffunction-sections -O2
LDSCRIPTS += $(AM_HOME)/scripts/SoC.ld
LDFLAGS   += --gc-sections -e _start

MAINARGS_MAX_LEN = 64
MAINARGS_PLACEHOLDER = the_insert-arg_rule_in_Makefile_will_insert_mainargs_here
CFLAGS += -DMAINARGS_MAX_LEN=$(MAINARGS_MAX_LEN) -DMAINARGS_PLACEHOLDER=$(MAINARGS_PLACEHOLDER)

insert-arg: image
	@python $(AM_HOME)/tools/insert-arg.py $(IMAGE).bin $(MAINARGS_MAX_LEN) $(MAINARGS_PLACEHOLDER) "$(mainargs)"

image: image-dep
	@$(OBJDUMP) -d $(IMAGE).elf > $(IMAGE).txt
	@echo + OBJCOPY "->" $(IMAGE_REL).bin
	@$(OBJCOPY) -S --set-section-flags .bss=alloc,contents -O binary $(IMAGE).elf $(IMAGE).bin

run: insert-arg
	$(MAKE) -C $(SIM_HOME) ARCH=$(ARCH) TRACE=$(TRACE) \
	PERF=$(PERF) BATCH=$(BATCH) IMAGE=$(IMAGE).bin \
	MEM_LATENCY=$(MEM_LATENCY) \
	sim

.PHONY: insert-arg
