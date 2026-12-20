#define CLI_VERSION "1.0.0"
#include "cli.h"
#include "pios/bin.h"
#include "pios/display.h"

PIOS_PACKAGE_VERSION(CLI_VERSION);

__attribute__((noreturn)) void _start(int argc, char **argv)
{
    const char *usage = "hud [on|off|toggle|status]";
    unsigned op = HUD_STATUS;
    if (argc == 2) {
        if (cli_info("hud", argv[1], usage, 1)) sys_exit(0);
        if (str_eq("on", argv[1])) op = HUD_ON;
        else if (str_eq("off", argv[1])) op = HUD_OFF;
        else if (str_eq("toggle", argv[1])) op = HUD_TOGGLE;
        else if (!str_eq("status", argv[1])) op = HUD_TOGGLE + 1;
    } else if (argc != 1) op = HUD_TOGGLE + 1;
    if (op > HUD_TOGGLE) {
        put("Usage: "); put(usage);
        sys_exit(2);
    }
    struct display_hud_status s;
    int rc = (int)svc3(SYS_DISPLAY_HUD, op, (uint32_t)(uintptr_t)&s, sizeof s);
    if (rc < 0) {
        if (rc == -ENOSYS_) put("hud: kernel has no display HUD support");
        else put_err(rc);
        sys_exit(1);
    }
    if (s.version != HUD_ABI_VERSION) {
        put("hud: unsupported display ABI");
        sys_exit(1);
    }
    put(s.flags & HUD_ENABLED ? "HUD on" : "HUD off");
    if (s.flags & HUD_GRAPHICS) {
        put("\n"); put_uint(s.frames); put(" frames, ");
        put_uint(s.fps); put(" FPS");
        if (s.frame_ms) { put(", "); put_uint(s.frame_ms); put(" ms last frame"); }
        put("\nRAM "); put_uint(s.ram_kib); put(" KiB");
        if (s.flags & HUD_CPU_VALID) {
            put(", app CPU "); put_uint(s.cpu_percent); put("%");
        }
    } else if (s.flags & HUD_ENABLED) put(" (visible in graphics apps)");
    put("\n");
    sys_exit(0);
}
