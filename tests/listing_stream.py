"""Read-only listing cursors and ARM PTY/file/pipe output without a 208 B cap."""
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(root / "tools"))
from arm import Vita


def native_cursors():
    source = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "pios.h"
#include "pios/proc.h"
#include "pios/service.h"

unsigned uptime_ms;
int online;
void proc_wake_blocked(void) {} /* Native cursor fixture has no processes. */
int log_cursor(const char *, char *);
static enum service_state state(void) { return SERVICE_ON; }

int main(void)
{
    char out[MSG], names[24][12];
    struct service services[24] = {0};
    for (unsigned i = 0; i < 24; i++) {
        snprintf(names[i], sizeof names[i], "service%02u", i);
        services[i].name = names[i];
        services[i].state = state;
        service_register(&services[i]);
    }
    assert(service_request("", SERVICE_LIST, out) == -EINVAL_);
    assert(service_list_at(0, out) == 1 && !strcmp(out, "service00 starting"));
    assert(service_list_at(23, out) == 1 && !strcmp(out, "service23 starting"));
    assert(service_list_at(24, out) == 0);
    for (unsigned i = 0; i < 64; i++) {
        uptime_ms = i;
        klog("test", "log", "OK");
    }
    assert(!log_cursor("@snapshot", out) && !strcmp(out, "0 64"));
    assert(!log_cursor("@record:0", out) && !strcmp(out, "0 test log OK"));
    uptime_ms = 64;
    klog("test", "log", "OK");
    assert(log_cursor("@record:0", out) == -EAGAIN_);
    assert(!log_cursor("@record:1", out) && !strcmp(out, "1 test log OK"));
    assert(!log_cursor("@record:63", out) && !strcmp(out, "63 test log OK"));
    assert(!log_cursor("@snapshot", out) && !strcmp(out, "1 64"));
    return 0;
}
'''
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / "listing"
        subprocess.run([
            os.getenv("CC", "cc"), "-Wall", "-Wextra", "-Werror",
            "-Iinclude", "kernel/log.c", "kernel/service.c", "-x", "c", "-",
            "-o", str(exe),
        ], input=source, text=True, check=True, cwd=root)
        subprocess.run([exe], check=True)


def arm_listings():
    v = Vita(build=os.getenv("PIOS_LISTING_BUILD") or os.getenv("PIOS_ARM_BUILD", "build-legacy"))
    try:
        sid = v.command("@open").split()[1]
        cmd_prefix = "@s" + sid + ":"
        assert v.command(cmd_prefix + "@pty 00180050") == "OK"
        prompt = b"/tmp $ "

        def request(line=b""):
            reply_bytes = bytearray()
            for _ in range(300):
                reply = v.command(cmd_prefix + "@io" + line[:54].hex())
                assert reply.startswith("+"), reply
                line = line[int(reply[1:3], 16):]
                reply_bytes.extend(bytes.fromhex(reply[3:]))
                if not line and reply_bytes.endswith(prompt):
                    return bytes(reply_bytes)
            raise AssertionError(reply_bytes[-500:])

        assert request() == prompt
        entries = [row for row in request(b"ls /bin\r").splitlines()[1:-1] if row]
        assert b"[offset " not in b"\n".join(entries) and len(entries) > 30, entries
        old_page = request(b"ls /bin 5\r")
        assert b"[offset " in old_page and entries[5] in old_page.splitlines(), old_page
        counted = request(b"ls /bin | wc -l\r")
        assert str(len(entries)).encode() in counted.splitlines(), counted
        request(b"ls /bin > listing\r")
        assert b"\r\n" + str(len(entries)).encode() + b"\r\n" in request(b"wc -l listing\r")

        for i in range(70):
            line = f"{i} test listing-event OK".encode()
            v.cpu.mem_write(v.buffer, line + b"\x00")
            v.call("log_commit", v.buffer)
        # A leading space keeps history from trying, and logging, the absent card.
        default_log = request(b" dmesg\r")
        assert b"omitted" not in default_log, default_log
        default_rows = [int(x) for x in re.findall(rb"^(\d+) test listing-event OK\r?$", default_log, re.M)]
        assert default_rows == list(range(6, 70)), default_rows
        full_log = request(b" dmesg --all\r")
        got = [int(x) for x in re.findall(rb"^(\d+) test listing-event OK\r?$", full_log, re.M)]
        assert got == list(range(6, 70)), got
        piped = request(b" dmesg | wc -l\r")
        assert b"64" in piped.splitlines(), piped
        alias = request(b" cat /proc/kmsg\r")
        assert [int(x) for x in re.findall(rb"^(\d+) test listing-event OK\r?$", alias, re.M)] == list(range(6,70))
        skip = request(b" dmesg 3\r")
        assert [int(x) for x in re.findall(rb"^(\d+) test listing-event OK\r?$", skip, re.M)] == list(range(6,67))
        print("ARM PTY/file/pipe listings, legacy pages and complete log cursor OK")
    finally:
        v.close()


native_cursors()
arm_listings()
