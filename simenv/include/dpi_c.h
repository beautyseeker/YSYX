#pragma once
#include <stdint.h>   // uint32_t：本头自包含，不再依赖调用方先包含 common.h
#include <cstdlib>

extern "C" void handle_sys_brk();
extern "C" void handle_mem_access_error(uint32_t addr, uint32_t mapped_addr);
extern "C" const char* get_img_path();
extern "C" void mmio_write(uint32_t io_addr, int data, uint32_t wmask);
