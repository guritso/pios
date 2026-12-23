#include <stdio.h>
#include <string.h>
#include "pios.h"
#include "pios/light.h"
#include "pios/proc.h"
#include "pios/storage.h"
#include "drivers/video/idle.h"

static unsigned dim_after, off_after, last_activity, state;
static int initialized;
static unsigned pulse_start, pulse_duration, pulse_percent;

static int valid_policy(unsigned dim, unsigned off)
{
    return dim <= LIGHT_IDLE_MAX_SECONDS && off <= LIGHT_IDLE_MAX_SECONDS &&
           (!dim || !off || dim < off);
}

static int read_uint(const char **p, unsigned *out)
{
    const char *s = *p;
    unsigned value = 0;
    if (*s < '0' || *s > '9') return 0;
    while (*s >= '0' && *s <= '9') {
        unsigned digit = (unsigned)(*s++ - '0');
        if (value > (LIGHT_IDLE_MAX_SECONDS - digit) / 10) return 0;
        value = value * 10 + digit;
    }
    *out = value;
    *p = s;
    return 1;
}

static int parse_policy(const char *s, unsigned *dim, unsigned *off)
{
    if (strncmp(s, "dim=", 4)) return 0;
    s += 4;
    if (!read_uint(&s, dim)) return 0;
    if (*s == '\r') s++;
    if (*s++ != '\n' || strncmp(s, "off=", 4)) return 0;
    s += 4;
    if (!read_uint(&s, off)) return 0;
    if (*s == '\r') s++;
    if (*s == '\n') s++;
    return !*s && valid_policy(*dim, *off);
}

static unsigned effective(unsigned value)
{
    if (state == LIGHT_IDLE_OFF) return 0;
    if (state != LIGHT_IDLE_DIM) {
        if (pulse_duration) return (value * pulse_percent + 50) / 100;
        return value;
    }
    /* The SC6531E white LED control is quantised to 16 nonzero levels;
       below 4% the SDK rounds to zero. A visible dim state must remain
       visible even at the lowest nonzero brightness. */
    unsigned half = (value + 1) / 2;
    return value >= 4 && half < 4 ? 4 : half;
}

static void apply_state(unsigned next)
{
    state = next;
    if (next != LIGHT_IDLE_AWAKE) pulse_duration = 0;
    brightness(effective(light));
}

/* The driver owns the deadline independently of the requesting process.
 * Never change the user's brightness setting or the inactivity timer. */
static void expire_pulse(void)
{
    if (pulse_duration && uptime_ms - pulse_start >= pulse_duration) {
        pulse_duration = 0;
        if (state == LIGHT_IDLE_AWAKE) brightness(light);
    }
}

int display_backlight_pulse(unsigned percent, unsigned duration_ms)
{
    if (percent > 100 || !duration_ms || duration_ms > 0x7fffffffu)
        return -EINVAL_;
    display_idle_init();
    if (state != LIGHT_IDLE_AWAKE || !light) return 0;
    pulse_start = uptime_ms;
    pulse_duration = duration_ms;
    pulse_percent = percent;
    brightness(effective(light));
    return 0;
}

void display_idle_init(void)
{
    if (initialized) return;
    initialized = 1;
    last_activity = uptime_ms;
    state = LIGHT_IDLE_AWAKE;
    char text[64];
    unsigned dim, off;
    int n = sd_read_display_policy(text, sizeof text - 1);
    if (n < 0) {
        if (n != -ENOENT_) klog("display", "idle policy", errno_text(n));
        return;
    }
    text[n] = 0;
    if (!parse_policy(text, &dim, &off)) {
        klog("display", "idle policy", "invalid; disabled");
        return;
    }
    dim_after = dim;
    off_after = off;
}

void display_idle_tick(void)
{
    display_idle_init();
    /* Never brighten on timer wrap. State is monotonic until real input
       or an explicit successful reconfiguration resets the interval. */
    unsigned elapsed = uptime_ms - last_activity;
    if (state != LIGHT_IDLE_OFF && off_after && elapsed >= off_after * 1000u)
        apply_state(LIGHT_IDLE_OFF);
    else if (state == LIGHT_IDLE_AWAKE && dim_after && elapsed >= dim_after * 1000u)
        apply_state(LIGHT_IDLE_DIM);
    else expire_pulse();
}

int display_idle_activity(void)
{
    display_idle_init();
    last_activity = uptime_ms;
    expire_pulse();
    if (state == LIGHT_IDLE_AWAKE) return 0;
    apply_state(LIGHT_IDLE_AWAKE);
    return 1;
}

void display_backlight_set(unsigned percent)
{
    light = percent;
    /* A remote brightness request is not physical input and cannot turn
       a blanked panel back on. Store it for the next wake. */
    if (state != LIGHT_IDLE_OFF) brightness(effective(light));
}

int display_idle_control(unsigned op, unsigned dim_seconds, unsigned off_seconds)
{
    display_idle_init();
    switch (op) {
    case LIGHT_IDLE_DIM_READ: return (int)dim_after;
    case LIGHT_IDLE_OFF_READ: return (int)off_after;
    case LIGHT_IDLE_STATE_READ: return (int)state;
    case LIGHT_IDLE_SET:
        if (!valid_policy(dim_seconds, off_seconds)) return -EINVAL_;
        break;
    default: return -EINVAL_;
    }
    char text[64];
    int n = snprintf(text, sizeof text, "dim=%u\noff=%u\n", dim_seconds, off_seconds);
    if (n <= 0 || (unsigned)n >= sizeof text) return -EINVAL_;
    int rc = sd_write_display_policy(text, (unsigned)n);
    if (rc < 0) return rc; /* Do not change live policy unless saved. */
    dim_after = dim_seconds;
    off_after = off_seconds;
    last_activity = uptime_ms;
    if (state != LIGHT_IDLE_AWAKE) apply_state(LIGHT_IDLE_AWAKE);
    return 0;
}
