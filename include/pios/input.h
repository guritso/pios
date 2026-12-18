#pragma once
#include <stdint.h>
enum { INPUT_TICK, INPUT_PRESS, INPUT_RELEASE, INPUT_DROPPED };
struct input_event { uint16_t type, key; uint32_t ms; };
#ifdef PIOS_INPUT_DRIVER
extern int input_owner;
int input_open(int pid);
void input_close(void);
int input_read(void *buf, unsigned len);
void input_key(int key, int pressed);
void input_tick(void);
#endif
