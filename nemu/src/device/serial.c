/***************************************************************************************
* Copyright (c) 2014-2024 Zihao Yu, Nanjing University
*
* NEMU is licensed under Mulan PSL v2.
* You can use this software according to the terms and conditions of the Mulan PSL v2.
* You may obtain a copy of Mulan PSL v2 at:
*          http://license.coscl.org.cn/MulanPSL2
*
* THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND,
* EITHER EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT,
* MERCHANTABILITY OR FIT FOR A PARTICULAR PURPOSE.
*
* See the Mulan PSL v2 for more details.
***************************************************************************************/

#include <utils.h>
#include <device/map.h>
#include <unistd.h>
#include <fcntl.h>

/* http://en.wikibooks.org/wiki/Serial_Programming/8250_UART_Programming */
// NOTE: this is compatible to 16550

#define CH_OFFSET  0
#define LSR_OFFSET 5
#define LSR_DR     0x01
#define LSR_THRE   0x20
#define LSR_TEMT   0x40

static uint8_t *serial_base = NULL;
/* LSR 探测到输入时先缓存一字节，避免随后读 RBR 丢字 */
static int rx_cache = -1;

static void serial_putc(char ch) {
  MUXDEF(CONFIG_TARGET_AM, putch(ch), putc(ch, stderr));
}

/* 对应 native uart：非阻塞从 stdin 取一字节；无数据返回 -1（同 fgetc==EOF） */
static int serial_getc(void) {
  if (rx_cache >= 0) {
    int c = rx_cache;
    rx_cache = -1;
    return c;
  }
  unsigned char c;
  ssize_t n = read(STDIN_FILENO, &c, 1);
  if (n == 1) return c;
  return -1;
}

static int serial_can_getc(void) {
  if (rx_cache >= 0) return 1;
  unsigned char c;
  ssize_t n = read(STDIN_FILENO, &c, 1);
  if (n == 1) {
    rx_cache = c;
    return 1;
  }
  return 0;
}

static void serial_io_handler(uint32_t offset, int len, bool is_write) {
  assert(len == 1);
  switch (offset) {
    /* We bind the serial port with the host stderr in NEMU. */
    case CH_OFFSET:
      if (is_write) serial_putc(serial_base[0]);
      else {
        int c = serial_getc();
        /* 无输入时填 0xff；真正有数据时由 LSR.DR 区分，避免和 0xff 字节混淆 */
        serial_base[0] = (c < 0) ? 0xff : (uint8_t)c;
      }
      break;
    case LSR_OFFSET:
      if (!is_write) {
        serial_base[5] = LSR_THRE | LSR_TEMT | (serial_can_getc() ? LSR_DR : 0);
      }
      break;
    default: panic("do not support offset = %d", offset);
  }
}

void init_serial() {
  serial_base = new_space(8);
  /* 对应 native __am_uart_init：stdin 设为 O_NONBLOCK */
  int flags = fcntl(STDIN_FILENO, F_GETFL);
  assert(flags != -1);
  int ret = fcntl(STDIN_FILENO, F_SETFL, flags | O_NONBLOCK);
  assert(ret != -1);
#ifdef CONFIG_HAS_PORT_IO
  add_pio_map ("serial", CONFIG_SERIAL_PORT, serial_base, 8, serial_io_handler);
#else
  add_mmio_map("serial", CONFIG_SERIAL_MMIO, serial_base, 8, serial_io_handler);
#endif

}
