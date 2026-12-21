/* Display completion and resource counters independent of any renderer. */
#pragma once

enum { DISPLAY_SAMPLE_MS = 1000 };
static struct display_status display_stats = {.version = DISPLAY_STATUS_VERSION};
static unsigned sample_at, sample_frames, last_frame, cpu_start;
static int display_stats_owner, valid_frame, cpu_sample;

static unsigned display_now(void)
{
    return platform == VITA_BOARD ? sys_timer_ms() : uptime_ms;
}

__attribute__((noinline, used)) void display_status_read(struct display_status *out)
{
    *out = display_stats;
}

static void display_stats_tick(int owner)
{
    if (!owner && !display_stats_owner) return;
    unsigned now = display_now();
    if (owner != display_stats_owner) {
        display_stats = (struct display_status){.version = DISPLAY_STATUS_VERSION};
        display_stats_owner = owner;
        sample_at = now;
        sample_frames = 0;
        valid_frame = 0;
        cpu_sample = display_owner_cpu(owner, &cpu_start);
        if (owner) {
            unsigned bytes, total;
            display_stats.flags = DISPLAY_GRAPHICS;
            if (ram_usage_bytes(&bytes, &total)) display_stats.ram_kib = bytes / 1024;
        }
        return;
    }
    unsigned elapsed = now - sample_at;
    if (elapsed < DISPLAY_SAMPLE_MS) return;

    unsigned bytes, total;
    if (ram_usage_bytes(&bytes, &total)) display_stats.ram_kib = bytes / 1024;
    unsigned displayed = display_stats.frames - sample_frames;
    display_stats.fps = elapsed <= 60000 ? (displayed * 1000 + elapsed / 2) / elapsed : 0;
    if (!valid_frame || now - last_frame >= DISPLAY_SAMPLE_MS) display_stats.frame_ms = 0;
    unsigned cpu = 0;
    int valid = display_owner_cpu(owner, &cpu);
    display_stats.flags &= ~DISPLAY_CPU_VALID;
    if (valid && cpu_sample && elapsed <= 60000 && cpu - cpu_start <= elapsed) {
        display_stats.cpu_percent = ((cpu - cpu_start) * 100 + elapsed / 2) / elapsed;
        display_stats.flags |= DISPLAY_CPU_VALID;
    }
    cpu_sample = valid;
    cpu_start = cpu;
    sample_at = now;
    sample_frames = display_stats.frames;
}

static void display_scene_done(int owner, unsigned now)
{
    if (!owner || owner != display_stats_owner) return;
    if (valid_frame) display_stats.frame_ms = now - last_frame;
    last_frame = now;
    valid_frame = 1;
    ++display_stats.frames;
}
