#include "am.h"
#include "arch/SoC.h"

static uint16_t win_w = 640, win_h = 480;
extern char _vmem_start[];
extern char _vmem_end[];

void __am_gpu_init() {

}

void __am_gpu_config(AM_GPU_CONFIG_T *cfg) {
  *cfg = (AM_GPU_CONFIG_T) {
    .present = true, .has_accel = false,
    .width = win_w, .height = win_h,
    .vmemsz = win_w * win_h * sizeof(uint32_t)
  };
}

void __am_gpu_fbdraw(AM_GPU_FBDRAW_T *ctl) {

  for(int i = 0; i < ctl->h; i ++) {
    uint64_t fb_offset = ((ctl->y + i) * win_w + ctl->x) * sizeof(uint32_t);
    uint32_t *dst = (uint32_t *)(uintptr_t)(VGA_FB_BASE + fb_offset);
    uint32_t *src = (uint32_t *)(ctl->pixels + i * ctl->w * sizeof(uint32_t));
    for(int j = 0; j < ctl->w; j ++) dst[j] = src[j];
  }
}

void __am_gpu_status(AM_GPU_STATUS_T *status) {
  status->ready = true;
}
