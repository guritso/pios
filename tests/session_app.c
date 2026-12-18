/* Run as a real package in tests/sessions_abi.py. */
#include "env.h"
#include "pios/input.h"

static int group(void) { return svc3(SYS_GETPGRP, 0, 0, 0); }
static int pid(void) { return svc3(SYS_GETPID, 0, 0, 0); }

__attribute__((noreturn)) void _start(int argc, char **argv, char **envp)
{
    env_init(envp);
    if (argc != 2) sys_exit(2);
    if (str_eq(argv[1], "bytes")) {
        unsigned char buf[256];
        for (unsigned i = 0; i < sizeof buf; i++) buf[i] = i;
        sys_write(2, buf, sizeof buf);
    } else if (str_eq(argv[1], "flood")) {
        char bytes[803];
        for (unsigned i = 0; i < sizeof bytes; i++) bytes[i] = 'A' + (i & 15);
        if (sys_write(1, bytes, sizeof bytes) != sizeof bytes) sys_exit(3);
        if (sys_write(2, bytes, sizeof bytes) != sizeof bytes) sys_exit(4);
        put("END");
    } else if (str_eq(argv[1], "devices")) {
        if (getenv("DISPLAY")) sys_exit(2);
        int keys = sys_open("/dev/input0", O_RDONLY);
        int fb = sys_open("/dev/fb0", O_WRONLY);
        if (keys < 0 || fb < 0 || sys_close(fb)) sys_exit(3);
        struct input_event e;
        while (sys_read(keys, &e, sizeof e) == sizeof e)
            if (e.type == INPUT_PRESS) { put_uint(e.key); break; }
    } else if (str_eq(argv[1], "parent")) {
        if (group() != pid()) sys_exit(2);
        char *args[] = {"probe", "child", 0};
        int child = spawnve("/bin/probe", 2, args, environ);
        if (child <= 0) sys_exit(3);
        put("parent ");
        put_uint(group());
        put("\n");
        int status;
        sys_wait(child, &status);
        put("parent survived");
    } else if (str_eq(argv[1], "child")) {
        put("child ");
        put_uint(group());
        put("\n");
        for (;;) __asm__ volatile("nop");
    } else if (str_eq(argv[1], "exec")) {
        if (!getenv("TEST") || !str_eq(getenv("TEST"), "abc")) sys_exit(2);
        if (setenv("TEST", "changed", 1) || setenv("TEST", "skip", 0) ||
            unsetenv("PATH")) sys_exit(3);
        char *args[] = {"probe", "after", 0};
        execve("/bin/probe", args, environ);
        sys_exit(4);
    } else if (str_eq(argv[1], "after")) {
        if (!getenv("PATH") && getenv("TEST")) put(getenv("TEST"));
    }
    sys_exit(0);
}
