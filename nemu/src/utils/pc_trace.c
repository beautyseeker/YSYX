#include <pc_trace.h>
#ifndef CONFIG_TARGET_AM
static FILE *pc_trace;

void pc_trace_flush(void) {
  if (pc_trace && fflush(pc_trace) != 0) {
    perror("PC trace flush");
    exit(1);
  }
}

static void close_pc_trace(void) {
  if (pc_trace && fclose(pc_trace) != 0) {
    perror("PC trace close");
    _Exit(1);
  }
  pc_trace = NULL;
}

void init_pc_trace(const char *path) {
  if (!path) return;
  pc_trace = fopen(path, "w");
  Assert(pc_trace, "cannot open PC trace '%s'", path);
  setvbuf(pc_trace, NULL, _IOFBF, 1 << 20);
  atexit(close_pc_trace);
}

void pc_trace_write(vaddr_t pc) {
  if (pc_trace && fprintf(pc_trace, FMT_WORD "\n", pc) < 0) {
    perror("PC trace write");
    exit(1);
  }
}
#endif
