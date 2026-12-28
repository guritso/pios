#include <string.h>
#include "pios.h"
#include "pios/proc.h"
#define PIOS_INPUT_DRIVER
#include "pios/input.h"
#include "drivers/video/windows.h"

int input_owner;
unsigned input_routing;
enum { N_EVENTS = 32 };
static struct input_event events[N_EVENTS];
static unsigned head, count, last_tick, text_generation;
static int tick, dropped;

int input_open(int pid)
{
    if (input_owner) return -EBUSY_;
    input_owner = pid;
    ++text_generation;
    input_routing = 0;
    head = count = tick = dropped = 0;
    last_tick = uptime_ms;
    return 0;
}

void input_close(void) { input_owner = 0; input_routing = 0; ++text_generation; }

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
    wm_physical_key();
}

void input_tick(void)
{
    if (!input_owner || uptime_ms - last_tick < 40) return;
    last_tick = uptime_ms;
    tick = 1;
    proc_input_wake(input_owner);
    wm_clock();
}

int input_tap(unsigned key)
{
    if (!input_owner) return -ENODEV_;
    /* Never evict a real keypad event, nor leave a virtual key held. */
    if (count > N_EVENTS - 2 || dropped) return -EAGAIN_;
    input_key(key, 1);
    input_key(key, 0);
    return 0;
}

int input_text_target(struct uinput_target *target)
{
    if (!input_owner || !(input_routing & INPUT_ROUTE_TEXT)) return -ENODEV_;
    *target=(struct uinput_target){(uint32_t)input_owner,text_generation};
    return 0;
}

int input_set_routes(int pid,unsigned flags)
{
    if(flags & ~(INPUT_ROUTE_HASH|INPUT_ROUTE_INTERRUPT|INPUT_ROUTE_FN|INPUT_ROUTE_TEXT|INPUT_ROUTE_POWER))return -EINVAL_;
    if(pid!=input_owner || ((flags & INPUT_ROUTE_POWER) && pid!=wm_owner))return -EACCES_;
    if((input_routing^flags)&INPUT_ROUTE_TEXT)++text_generation;
    input_routing=flags;return 0;
}

int input_text(const struct uinput_text *text)
{
    if (text->codepoint < 32 || text->codepoint > 126) return -EINVAL_;
    struct uinput_target t;
    if(input_text_target(&t)<0 || t.pid!=text->target.pid || t.generation!=text->target.generation)
        return -EPIPE_;
    if(count==N_EVENTS || dropped) return -EAGAIN_;
    events[(head+count++)%N_EVENTS]=(struct input_event){INPUT_TEXT,text->codepoint,uptime_ms};
    proc_input_wake(input_owner);
    wm_physical_key();
    return 0;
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
