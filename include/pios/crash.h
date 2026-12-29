#pragma once
#ifdef PIOS_NOR_BOOT
struct trapframe;
enum { TRACE_DISK=TASK_COUNT, TRACE_PROC, TRACE_SSH, TRACE_LOG, TRACE_STACK, TRACE_LIVE };
void crash_mark(unsigned phase, unsigned pid);
void crash_fault(const struct trapframe *, unsigned pid);
void crash_init(void);
void crash_tick(unsigned now);
void crash_stop(int mode);
void crash_detach(void);
int crash_read(const char *,char *);
unsigned log_tail(char (*out)[88], unsigned capacity);
unsigned log_sequence(void);
#else
#define crash_mark(phase,pid) ((void)0)
#endif
