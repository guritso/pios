#pragma once
#include <stdint.h>
enum { INPUT_TICK, INPUT_PRESS, INPUT_RELEASE, INPUT_DROPPED, INPUT_TEXT };
struct input_event { uint16_t type, key; uint32_t ms; };
/* /dev/input0 ioctl: 1 event or 0 if none. Both event.ms and now_ms use
 * the same wrapping millisecond uptime clock. now_ms is always populated. */
enum { INPUTIO_POLL = 0x4901, INPUTIO_ROUTING };
enum { INPUT_ROUTE_HASH = 1u, INPUT_ROUTE_INTERRUPT = 2u, INPUT_ROUTE_FN = 4u, INPUT_ROUTE_TEXT = 8u, INPUT_ROUTE_POWER = 16u };
/* An unreserved system-modifier chord, delivered only to an opt-in owner.
 * The lower key value is unchanged. Reserved system chords never leak. */
enum { INPUT_FN = 0x200u, INPUT_RED = 0x103u, INPUT_POWER = 0x180u };
struct input_poll { struct input_event event; uint32_t now_ms; };
/* PiOS virtual keypad: one native-endian uint16_t logical key per write.
 * A successful write atomically queues a short press/release pair. */
#define UINPUT_DEVICE "/dev/uinput"
/* Text is separate from physical key symbols. This version carries printable
 * ASCII only, in event.key. No control bytes or Enter are implied. Capture a
 * target first; a focus change invalidates it rather than typing elsewhere. */
enum { UINPUTIO_TEXT_TARGET = 0x5501, UINPUTIO_TEXT, UINPUTIO_ACTIVITY };
struct uinput_target { uint32_t pid, generation; };
struct uinput_text { struct uinput_target target; uint32_t codepoint; };
#ifdef PIOS_INPUT_DRIVER
extern int input_owner;
extern unsigned input_routing; /* Exclusive owner only; reset on close. */
int input_open(int pid);
void input_close(void);
int input_read(void *buf, unsigned len);
int input_keys_pending(void);
void input_key(int key, int pressed);
int input_tap(unsigned key);
int input_set_routes(int pid,unsigned flags);
int console_virtual_tap(unsigned key);
int input_text_target(struct uinput_target *target);
int input_text(const struct uinput_text *text);
int console_virtual_text_target(struct uinput_target *target);
int console_virtual_text(const struct uinput_text *text);
void input_tick(void);
#endif
