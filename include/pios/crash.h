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
unsigned log_oldest(void);
const char *log_line(unsigned serial);
/* /var/log/kernel.log: the RAM ring's lines, appended in batches. */
void kmsg_init(unsigned now);
void kmsg_tick(unsigned now);
void kmsg_flush(void);
void kmsg_detach(void);
unsigned kmsg_filed(void); /* First serial that is not in the file. */
#else
#define crash_mark(phase,pid) ((void)0)
#endif
