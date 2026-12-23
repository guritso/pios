"""ARM console-action journal: immutable opens, wrap, gap and read-only semantics."""
import os
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from arm import Vita
from proc import compile_user_elf


verbs = ["play-pause", "previous", "next", "volume-up", "volume-down"]
fresh = "v1 26\n" + "".join(f"{i} {verbs[(i-1)%5]}\n" for i in range(11, 27))

# Drive the real userspace SVC interface. Do not depend on internal FD
# functions surviving optimizations/LTO as separate symbols.
elf = compile_user_elf(r'''
static const char path[] = "/proc/console-actions";
static void check(int ok, int code) { if (!ok) sys_exit(code); }
static unsigned length(const char *s) {
    const char *end = s; while (*end) ++end; return (unsigned)(end - s);
}
static int equal(const char *a, const char *b) {
    while (*a && *a == *b) { ++a; ++b; } return *a == *b;
}
static void verify(int fd, const char *expected) {
    char buf[3];
    while (*expected) {
        int n = sys_read(fd, buf, sizeof buf);
        check(n > 0 && n <= 3, 40);
        for (int i = 0; i < n; ++i)
            check(*expected && *expected++ == buf[i], 41);
    }
    check(sys_read(fd, buf, 1) == 0, 42);
}
static void barrier(char c) {
    sys_write(1, &c, 1);
    svc3(53, 1000, 0, 0); /* SYS_SLEEP_MS */
}
void _start(void) {
    for (int mode = 1; mode <= 32; mode <<= 1)
        check(sys_open(path, mode) == -30, 1);
    check(sys_open(path, 2) == -30, 2);
    int fd = sys_open(path, 0);
    check(fd >= 0, 3);
    check(sys_write(fd, "shot", 4) == -9, 20);
    verify(fd, "v1 0\n");
    check(sys_close(fd) == 0, 4);
    barrier('A');

    fd = sys_open(path, 0);
    char prefix[2];
    check(fd >= 0 && sys_read(fd, prefix, 2) == 2, 5);
    check(prefix[0] == 'v' && prefix[1] == '1', 6);
    check(svc3(48, fd, 8, 0) == 8, 7); /* SYS_DUP */
    check(sys_close(fd) == 0, 8);
    barrier('B');
    const char *old = "v1 2\n1 play-pause\n2 previous\n";
    verify(8, old + 2);
    check(svc3(19, 8, 0, 2) == (int)length(old), 9); /* SYS_LSEEK */
    check(svc3(19, 8, 0, 0) == 0, 10);
    verify(8, old);
    check(sys_close(8) == 0, 11);
    fd = sys_open(path, 0);
    check(fd >= 0, 12);
    verify(fd, FRESH);
    check(sys_close(fd) == 0, 13);
    barrier('C');

    fd = sys_open(path, 0);
    check(fd >= 0, 14);
    verify(fd, "v1 2\n4294967295 volume-down\n0 volume-up\n1 next\n2 previous\n");
    check(sys_close(fd) == 0, 15);
    char name[512];
    fd = sys_open("/proc", 64);
    check(fd >= 0, 16);
    int rc, found = 0;
    while ((rc = svc3(58, fd, (uint32_t)(uintptr_t)name, sizeof name)) > 0)
        if (equal(name, "console-actions")) found = 1;
    check(!rc && found, 17);
    check(sys_close(fd) == 0, 18);
    for (int i = 0; i < 64; ++i) {
        fd = sys_open(path, 0);
        check(fd >= 0 && sys_close(fd) == 0, 19);
    }
    sys_exit(0);
}
'''.replace("FRESH", '"' + fresh.replace("\n", "\\n") + '"'))

v = Vita(build=os.getenv("PIOS_ARM_BUILD", "build-legacy"))
try:
    name = b"actions-test\0"
    addr = v.call("malloc", len(elf) + len(name))
    assert addr
    v.cpu.mem_write(addr, elf + name)
    pid = v.call("proc_create_elf_mem", addr, len(elf), 2, 0xffffffff, addr + len(elf))
    v.call("free", addr)
    assert pid > 0
    now = 0

    def barrier(expected):
        for _ in range(200):
            v.call("proc_run")
            if bytes(v.cpu.mem_read(v.addr["proc_stdout"], len(expected))) == expected:
                # Finish the sleep syscall before bringing the next events in.
                v.call("proc_run")
                return
            if v.call("proc_wait", pid, v.buffer) == pid:
                status = int.from_bytes(v.cpu.mem_read(v.buffer, 4), "little")
                raise AssertionError(("fixture exited before", expected, status))
        raise AssertionError(("barrier", expected, bytes(v.cpu.mem_read(v.addr["proc_stdout"], 16))))

    def wake():
        global now
        now += 1001
        v.put(v.addr["uptime_ms"], now)

    barrier(b"A")
    for i in (0, 1, 2, 6):
        v.call("console_action_emit", i)
    wake()
    barrier(b"AB")
    for i in range(2, 26):
        v.call("console_action_emit", 1 + i % 5)
    wake()
    barrier(b"ABC")

    # Exercise uint32 serial rollover without billions of presses.
    v.put(v.addr["console_head"], 0xfffffffe)
    v.put(v.addr["console_count"], 0)
    for i in (5, 4, 3, 2):
        v.call("console_action_emit", i)
    wake()
    for _ in range(500):
        v.call("proc_run")
        if v.call("proc_wait", pid, v.buffer) == pid:
            status = int.from_bytes(v.cpu.mem_read(v.buffer, 4), "little")
            assert status == 0, status
            break
    else:
        raise AssertionError("fixture did not complete")
    print("ARM console action snapshots, shared offset/dup, rollover, gap, directory and read-only OK")
finally:
    v.close()
