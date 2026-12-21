#pragma once
#include <stdint.h>
enum { INPUT_TICK, INPUT_PRESS, INPUT_RELEASE, INPUT_DROPPED };
struct input_event { uint16_t type, key; uint32_t ms; };
/* /dev/input0 ioctl: 1 event or 0 if none; now_ms is always populated. */
enum { INPUTIO_POLL = 0x4901 };
struct input_poll { struct input_event event; uint32_t now_ms; };
#ifdef PIOS_INPUT_DRIVER
extern int input_owner;
int input_open(int pid);
void input_close(void);
int input_read(void *buf, unsigned len);
int input_keys_pending(void);
void input_key(int key, int pressed);
void input_tick(void);
#endif
