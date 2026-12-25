#include <stdio.h>
#include <string.h>
#include "pios.h"
#include "pios/light.h"
#define PIOS_DISPLAY_DRIVER
#include "pios/display.h"
#include "pios/proc.h"
#include "pios/storage.h"
#include "drivers/video/idle.h"

static unsigned dim_after, off_after, last_activity, state;
static unsigned saved_fps, saved_rotation = 90, saved_mode;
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
        if (value > (UINT32_MAX - digit) / 10) return 0;
        value = value * 10 + digit;
    }
    *out = value;
    *p = s;
    return 1;
}

/* The original two-field file remains valid. Accept optional fields in
 * any order, comments and CRLF; reject duplicate/unknown fields and overflow. */
static int parse_policy(const char *s, unsigned *dim, unsigned *off,
                        unsigned *fps, unsigned *degrees, unsigned *mode)
{
    unsigned seen=0;
    while (*s) {
        while (*s==' ' || *s=='\t' || *s=='\r' || *s=='\n') ++s;
        if (!*s) break;
        if (*s=='#') { while (*s && *s!='\n') ++s; continue; }
        unsigned bit, *out, n;
        if (!strncmp(s,"dim=",4)) { bit=1; out=dim; n=4; }
        else if (!strncmp(s,"off=",4)) { bit=2; out=off; n=4; }
        else if (!strncmp(s,"fps=",4)) { bit=4; out=fps; n=4; }
        else if (!strncmp(s,"rotation=",9)) { bit=8; out=degrees; n=9; }
        else if (!strncmp(s,"mode=",5)) { bit=16; out=mode; n=5; }
        else return 0;
        if (seen&bit) return 0;
        seen|=bit;
        s+=n;
        while (*s==' ' || *s=='\t') ++s;
        if (!read_uint(&s,out)) return 0;
        while (*s==' ' || *s=='\t') ++s;
        if (*s=='#') while (*s && *s!='\n') ++s;
        if (*s=='\r') ++s;
        if (*s=='\n') ++s;
        else if (*s) return 0;
    }
    return (seen&3)==3 && valid_policy(*dim,*off) && *fps<=DISP_FPS_MAX &&
        (*degrees==0 || *degrees==90 || *degrees==180 || *degrees==270) && *mode<DISP_MODES;
}

/* Preserve the original byte layout for the default display policy. The
 * worst-case canonical record fits the guarded SD writer's 64-byte limit. */
static int save_policy(unsigned dim,unsigned off,unsigned fps,unsigned degrees,unsigned mode)
{
    char text[64];
    int n=snprintf(text,sizeof text,"dim=%u\noff=%u\n",dim,off);
    if (n<=0 || (unsigned)n>=sizeof text) return -EINVAL_;
    if (fps) n+=snprintf(text+n,sizeof text-n,"fps=%u\n",fps);
    if (n<=0 || (unsigned)n>=sizeof text) return -EINVAL_;
    if (degrees!=90) n+=snprintf(text+n,sizeof text-n,"rotation=%u\n",degrees);
    if (n<=0 || (unsigned)n>=sizeof text) return -EINVAL_;
    if (mode) n+=snprintf(text+n,sizeof text-n,"mode=%u\n",mode);
    if (n<=0 || (unsigned)n>=sizeof text) return -EINVAL_;
    return sd_write_display_policy(text,(unsigned)n);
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
    char text[256];
    unsigned dim=0, off=0, fps=0, degrees=90, mode=0;
    int n = sd_read_display_policy(text, sizeof text - 1);
    if (n < 0) {
        if (n != -ENOENT_) klog("display", "idle policy", errno_text(n));
        return;
    }
    text[n] = 0;
    if (!parse_policy(text,&dim,&off,&fps,&degrees,&mode)) {
        klog("display", "policy", "invalid; defaults");
        return;
    }
    dim_after=dim; off_after=off;
    saved_fps=fps; saved_rotation=degrees; saved_mode=mode;
    display_set_fps(fps);
    display_rotation_request(degrees);
    if (mode && display_mode(mode)<0)
        klog("display","saved mode","unsupported; keeping PIO");
}

void display_idle_tick(void)
{
    display_idle_init();
    /* The request follows focus and descriptor lifetime. Do not wake an
       already blanked panel solely because a background/remote job opened
       a window. Begin the normal timeout again after the last active tick. */
    if(display_idle_inhibitor()>0){
        last_activity=uptime_ms;
        if(state==LIGHT_IDLE_DIM)apply_state(LIGHT_IDLE_AWAKE);
        expire_pulse();
        return;
    }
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
    int rc = save_policy(dim_seconds,off_seconds,saved_fps,saved_rotation,saved_mode);
    if (rc < 0) return rc; /* Do not change live policy unless saved. */
    dim_after = dim_seconds;
    off_after = off_seconds;
    last_activity = uptime_ms;
    if (state != LIGHT_IDLE_AWAKE) apply_state(LIGHT_IDLE_AWAKE);
    return 0;
}

/* One authoritative configuration owner: the existing idle storage path.
 * Legacy display modes remain immediate/volatile. New operations persist
 * before changing a live display setting, and do not reset inactivity. */
int display_control(unsigned op,unsigned value)
{
    if (op<DISP_MODES) return display_mode(op);
    display_idle_init();
    unsigned fps=saved_fps, degrees=saved_rotation, mode=saved_mode;
    switch (op) {
    case DISP_FPS_GET: return (int)fps;
    case DISP_MODE_GET_CONFIG: return (int)mode;
    case DISP_FPS_SET:
        if (value>DISP_FPS_MAX) return -EINVAL_;
        fps=value; break;
    case DISP_ROTATION_SET:
        if (value!=0 && value!=90 && value!=180 && value!=270) return -EINVAL_;
        degrees=value; break;
    case DISP_MODE_SET_CONFIG: {
        if (value>=DISP_MODES) return -EINVAL_;
        int rc=display_mode_validate(value ? value : DISP_PIO);
        if (rc<0) return rc;
        mode=value; break;
    }
    default: return -EINVAL_;
    }
    if (fps!=saved_fps || degrees!=saved_rotation || mode!=saved_mode) {
        int rc=save_policy(dim_after,off_after,fps,degrees,mode);
        if (rc<0) return rc;
        saved_fps=fps; saved_rotation=degrees; saved_mode=mode;
    }
    /* A repeated SET is also a request to reapply the stored value. */
    if (op==DISP_FPS_SET) { display_set_fps(fps); return (int)fps; }
    if (op==DISP_ROTATION_SET) { display_rotation_request(degrees); return (int)degrees; }
    int rc=display_mode(mode ? mode : DISP_PIO);
    return rc<0 ? rc : (int)mode;
}
