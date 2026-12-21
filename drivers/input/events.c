#include <string.h>
#include "pios.h"
#include "pios/proc.h"
#define PIOS_INPUT_DRIVER
#include "pios/input.h"

int input_owner;
enum { N_EVENTS = 32 };
static struct input_event events[N_EVENTS];
static unsigned head, count, last_tick;
static int tick, dropped;

int input_open(int pid)
{
    if (input_owner) return -EBUSY_;
    input_owner = pid;
    head = count = tick = dropped = 0;
    last_tick = uptime_ms;
    return 0;
}

void input_close(void) { input_owner = 0; }

void input_key(int key, int pressed)
{
    if (!input_owner) return;
    if (count == N_EVENTS) {
        head = (head + 1) % N_EVENTS;
        count--;
        dropped = 1;
    }
    events[(head + count++) % N_EVENTS] =
        (struct input_event){pressed ? INPUT_PRESS : INPUT_RELEASE, key, uptime_ms};
    proc_input_wake(input_owner);
}

void input_tick(void)
{
    if (!input_owner || uptime_ms - last_tick < 40) return;
    last_tick = uptime_ms;
    tick = 1;
    proc_input_wake(input_owner);
}

int input_keys_pending(void)
{
    return count || dropped;
}

int input_read(void *buf, unsigned len)
{
    if (len < sizeof(struct input_event)) return -EINVAL_;
    struct input_event e;
    if (dropped) {
        e = (struct input_event){INPUT_DROPPED, 0, uptime_ms};
        dropped = 0;
    } else if (count) {
        e = events[head];
        head = (head + 1) % N_EVENTS;
        count--;
    } else if (tick) {
        tick = 0;
        e = (struct input_event){INPUT_TICK, 0, uptime_ms};
    } else return -EAGAIN_;
    memcpy(buf, &e, sizeof e);
    return sizeof e;
}
