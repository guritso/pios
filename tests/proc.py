"""Phase 1 ARM926 process, MMU, SVC, IRQ preemption, and signal tests in Unicorn."""

import os
import subprocess
import tempfile
import unittest
from pathlib import Path

from unicorn import UC_ARCH_ARM, UC_HOOK_CODE, UC_HOOK_INTR, UC_MODE_THUMB, Uc
from unicorn.arm_const import (
    UC_ARM_REG_CPSR,
    UC_ARM_REG_LR,
    UC_ARM_REG_PC,
    UC_ARM_REG_R0,
    UC_ARM_REG_R1,
    UC_ARM_REG_R2,
    UC_ARM_REG_R3,
    UC_ARM_REG_SP,
    UC_ARM_REG_SPSR,
    UC_CPU_ARM_926,
)

BUILD = Path(os.environ.get("PIOS_ARM_BUILD", "build-legacy"))
BASE = 0x14000000
EXIT = BASE + 0x300000
USER_BASE = 0x00400000

SYSCALL_HEADER = r"""
#include <stdint.h>
static inline int svc3(int num, uint32_t a0, uint32_t a1, uint32_t a2) {
    register uint32_t r0 __asm__("r0") = a0;
    register uint32_t r1 __asm__("r1") = a1;
    register uint32_t r2 __asm__("r2") = a2;
    register int r7 __asm__("r7") = num;
    __asm__ volatile("svc #0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r7) : "memory");
    return (int)r0;
}
__attribute__((noreturn)) static void sys_exit(int code) {
    svc3(1, (uint32_t)code, 0, 0);
    for (;;);
}
static inline void sys_yield(void) { svc3(2, 0, 0, 0); }
static inline int sys_getpid(void) { return svc3(3, 0, 0, 0); }
static inline int sys_write(int fd, const void *buf, uint32_t len) {
    return svc3(4, (uint32_t)fd, (uint32_t)(uintptr_t)buf, len);
}
static inline int sys_kill(int pid, int sig) { return svc3(5, (uint32_t)pid, (uint32_t)sig, 0); }
static inline int sys_sigaction(int sig, void (*fn)(int), void (*restorer)(void)) {
    return svc3(6, (uint32_t)sig, (uint32_t)(uintptr_t)fn, (uint32_t)(uintptr_t)restorer);
}
static inline int sys_read(int fd, void *buf, uint32_t len) {
    return svc3(8, (uint32_t)fd, (uint32_t)(uintptr_t)buf, len);
}
static inline int sys_open(const char *path, int flags) {
    return svc3(9, (uint32_t)(uintptr_t)path, (uint32_t)flags, 0);
}
static inline int sys_close(int fd) { return svc3(10, (uint32_t)fd, 0, 0); }
static inline int sys_pipe(int fds[2]) {
    return svc3(11, (uint32_t)(uintptr_t)fds, 0, 0);
}
static inline int sys_spawn(const char *path) {
    return svc3(12, (uint32_t)(uintptr_t)path, 0, 0);
}
static inline int sys_wait(int pid, int *status) {
    return svc3(13, (uint32_t)pid, (uint32_t)(uintptr_t)status, 0);
}
static inline int sys_exec(const char *path) {
    return svc3(14, (uint32_t)(uintptr_t)path, 0, 0);
}
__attribute__((naked)) static void sig_restorer(void) {
    __asm__ volatile("movs r7, #7\n svc #0\n");
}
enum { O_RDONLY = 0, O_WRONLY = 1, O_RDWR = 2, O_CREAT = 4, O_TRUNC = 8,
       O_APPEND = 16, O_EXCL = 32 };
"""


def _compile(source, want_elf):
    with tempfile.TemporaryDirectory() as tmp:
        src = Path(tmp) / "u.c"
        elf = Path(tmp) / "u.elf"
        bin_path = Path(tmp) / "u.bin"
        src.write_text(SYSCALL_HEADER + source)
        link = (
            ["-Wl,-T," + str(Path(__file__).resolve().parents[1] / "arch/arm/user.ld")]
            if want_elf
            else [f"-Wl,-Ttext=0x{USER_BASE:08x}"]
        )
        subprocess.check_call(
            [
                "clang",
                "--target=arm-none-eabi",
                "-fuse-ld=lld",
                "-Oz",
                "-mthumb",
                "-fomit-frame-pointer",  # r7 carries the SVC number
                "-march=armv5te",
                "-ffreestanding",
                "-nostdlib",
                "-fno-asynchronous-unwind-tables",
                "-fno-unwind-tables",
                *link,
                "-Wl,-z,max-page-size=4096",
                "-Wl,-e,_start",
                str(src),
                "-o",
                str(elf),
            ]
        )
        if want_elf:
            import struct

            data = elf.read_bytes()
            phoff = struct.unpack_from("<I", data, 28)[0]
            phentsize = struct.unpack_from("<H", data, 42)[0]
            phnum = struct.unpack_from("<H", data, 44)[0]
            end = max(52, phoff + phentsize * phnum)
            for i in range(phnum):
                base = phoff + i * phentsize
                ptype, offset, _v, _p, filesz = struct.unpack_from("<5I", data, base)
                if ptype == 1 and filesz:
                    end = max(end, offset + filesz)
            return data[:end]
        subprocess.check_call(["llvm-objcopy", "-O", "binary", str(elf), str(bin_path)])
        nm = subprocess.check_output(["llvm-nm", "--defined-only", str(elf)], text=True)
        entry = next(
            int(a, 16)
            for a, _, s in (line.split(maxsplit=2) for line in nm.splitlines())
            if s == "_start"
        )
        # Thumb bit in ELF symbol or _start is compiled with -mthumb (bit 0 = 1).
        return bin_path.read_bytes(), (entry - USER_BASE) | 1


def compile_user(source):
    return _compile(source, False)


def compile_user_elf(source):
    return _compile(source, True)


def c_array(data):
    return ", ".join(f"0x{b:02x}" for b in data)


class ProcTests(unittest.TestCase):
    def setUp(self):
        table = subprocess.check_output(
            ["llvm-nm", "--defined-only", str(BUILD / "arm/pios.elf")], text=True
        )
        self.addr = {
            s: int(a, 16)
            for a, _, s in (line.split(maxsplit=2) for line in table.splitlines())
        }
        self.cpu = cpu = Uc(UC_ARCH_ARM, UC_MODE_THUMB)
        cpu.ctl_set_cpu_model(UC_CPU_ARM_926)
        cpu.mem_map(BASE, 4 << 20)
        cpu.mem_map(0x80000000, 0x2000)
        cpu.mem_map(0x81000000, 0x1000)
        cpu.mem_write(
            BASE, (BUILD / "pios.bin").read_bytes()[: self.addr["__image_size"]]
        )
        cpu.reg_write(UC_ARM_REG_CPSR, 0xDF)
        cpu.mem_write(self.addr["platform"], (1).to_bytes(4, "little"))
        self.irq_every = 0
        self.user_steps = 0
        self.last_user_cpsr = 0
        self.intrs = []
        cpu.hook_add(UC_HOOK_INTR, self.on_intr)
        cpu.hook_add(UC_HOOK_CODE, self.on_code, None, USER_BASE, USER_BASE + 0x400000 - 1)

        begin = self.addr["__bss_end"]
        size = self.call("app_mem_reserve", begin, 0x143FC000 - begin)
        self.assertGreater(size, 0)
        self.call("_malloc_init", begin, size)
        self.buf = self.call("malloc", 16384)
        self.call("proc_init")
        self.initial_free_pages = self.call("page_free_count")

    def on_code(self, cpu, addr, size, user):
        cpsr = cpu.reg_read(UC_ARM_REG_CPSR)
        self.last_user_cpsr = cpsr
        if self.irq_every and (cpsr & 0x9F) == 0x10:
            self.user_steps += 1
            if self.user_steps % self.irq_every == 0:
                cpu.mem_write(0x8100000C, (5).to_bytes(4, "little"))
                self.on_intr(cpu, 5, None)

    def on_intr(self, cpu, intno, user):
        cpsr = cpu.reg_read(UC_ARM_REG_CPSR)
        pc = cpu.reg_read(UC_ARM_REG_PC)
        self.intrs.append((intno, cpsr & 0x1F, pc))
        if intno == 2:
            cpu.reg_write(UC_ARM_REG_CPSR, (cpsr & ~0x3F) | 0x93)
            cpu.reg_write(UC_ARM_REG_SPSR, cpsr)
            cpu.reg_write(UC_ARM_REG_LR, pc)
            cpu.reg_write(UC_ARM_REG_PC, 0xFFFF0008)
        elif intno == 3:
            cpu.reg_write(UC_ARM_REG_CPSR, (cpsr & ~0x3F) | 0x97)
            cpu.reg_write(UC_ARM_REG_SPSR, cpsr)
            cpu.reg_write(UC_ARM_REG_LR, pc + 4)
            cpu.reg_write(UC_ARM_REG_PC, 0xFFFF000C)
        elif intno == 4:
            cpu.reg_write(UC_ARM_REG_CPSR, (cpsr & ~0x3F) | 0x97)
            cpu.reg_write(UC_ARM_REG_SPSR, cpsr)
            cpu.reg_write(UC_ARM_REG_LR, pc + 8)
            cpu.reg_write(UC_ARM_REG_PC, 0xFFFF0010)
        elif intno == 5:
            cpu.reg_write(UC_ARM_REG_CPSR, (cpsr & ~0x3F) | 0x92)
            cpu.reg_write(UC_ARM_REG_SPSR, cpsr)
            cpu.reg_write(UC_ARM_REG_LR, pc + 4)
            cpu.reg_write(UC_ARM_REG_PC, 0xFFFF0018)
        else:
            raise RuntimeError(f"Unexpected CPU exception {intno} at {pc:#x}")

    def call(self, name, *args):
        cpu = self.cpu
        cpu.reg_write(UC_ARM_REG_SP, BASE + 0x3BFFF0)
        for i, val in enumerate(args[4:]):
            cpu.mem_write(BASE + 0x3BFFF0 + i*4, val.to_bytes(4,"little"))
        cpu.reg_write(UC_ARM_REG_LR, EXIT | 1)
        for reg, val in zip((UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3), args):
            cpu.reg_write(reg, val)
        cpu.emu_start(self.addr[name] | 1, EXIT, count=20_000_000)
        if cpu.reg_read(UC_ARM_REG_PC) != EXIT:
            raise RuntimeError("ARM timeout: " + name)
        return cpu.reg_read(UC_ARM_REG_R0)

    def spawn(self, code, entry):
        self.cpu.mem_write(self.buf, code)
        pid = self.call("proc_create_user", self.buf, len(code), 1, entry)
        self.assertGreater(pid, 0)
        return pid

    def wait(self, pid):
        rc = self.call("proc_wait", pid, self.buf)
        self.assertEqual(rc, pid)
        return int.from_bytes(self.cpu.mem_read(self.buf, 4), "little")

    def stdout(self):
        n = int.from_bytes(self.cpu.mem_read(self.addr["proc_stdout_len"], 4), "little")
        return bytes(self.cpu.mem_read(self.addr["proc_stdout"], n)).decode("ascii")

    def test_dynamic_anonymous_pages_and_reclamation(self):
        code, entry = compile_user(r"""
            void _start(void) {
                volatile uint32_t *first = 0, *last = 0;
                for (unsigned i=0;i<280;i++) {
                    int va=svc3(61,0,0,0);
                    if (va<0) sys_exit(1);
                    volatile uint32_t *p=(void *)(uintptr_t)va;
                    if (*p) sys_exit(2);
                    *p=0x1970+i;
                    if (!i) first=p;
                    last=p;
                }
                if (*first!=0x1970 || *last!=0x1970+279 ||
                    (uintptr_t)last<0x00500000u) sys_exit(3);
                sys_exit(0);
            }
        """)
        p=self.spawn(code,entry)
        for _ in range(6):
            self.call("proc_run")
        self.assertEqual(self.wait(p),0)
        self.assertEqual(self.call("page_free_count"),self.initial_free_pages)

    def test_credentials(self):
        code, entry = compile_user(r"""
            void _start(void) {
                if (svc3(84,0,0,0) || svc3(85,0,0,0)) sys_exit(1);
                int pid = svc3(67,0,0,0);
                if (pid < 0) sys_exit(2);
                if (pid) {
                    int status;
                    if (sys_wait(pid,&status)!=pid) sys_exit(3);
                    if (svc3(86,0,0,0) || svc3(87,0,0,0)) sys_exit(4);
                    sys_exit(status);
                }
                if (svc3(89,20,0,0) || svc3(88,1000,0,0)) sys_exit(5);
                if (svc3(86,0,0,0)!=1000 || svc3(87,0,0,0)!=20) sys_exit(6);
                if (svc3(88,0,0,0)!=-1 || svc3(89,0,0,0)!=-1) sys_exit(7);
                if (svc3(31,0,0,0)!=-1 || svc3(57,0,0,0)!=-1 ||
                    svc3(79,1,0,0)!=-1 || sys_kill(1,9)!=-1) sys_exit(8);
                if (sys_open("/sd/EtC/vita.key",0)!=-13 ||
                    sys_open("../root/.ssh/authorized_keys",0)!=-13 ||
                    sys_open("/dev/uinput",1)!=-13 ||
                    sys_exec("/sd/etc/bad")!=-13) sys_exit(9);
                if (sys_open("/proc/meminfo",0)<0) sys_exit(10);
                pid=svc3(67,0,0,0);
                if (pid<0) sys_exit(11);
                if (!pid) sys_exit(svc3(84,0,0,0)==1000 && svc3(85,0,0,0)==20 ? 0:12);
                int status;
                if (sys_wait(pid,&status)!=pid) sys_exit(13);
                sys_exit(status);
            }
        """)
        pid = self.spawn(code, entry)
        for _ in range(4): self.call("proc_run")
        self.assertEqual(self.wait(pid),0)

    def test_proc_status(self):
        code, entry = compile_user(r"""
            void _start(void) {
                if (sys_open("/proc/4294967297/status", O_RDONLY) != -2) sys_exit(1);
                int dir = sys_open("/proc/1", 64);
                char name[16];
                if (dir < 0 || svc3(20, dir, (uintptr_t)name, sizeof name) != 1 ||
                    name[0] != 's') sys_exit(2);
                sys_close(dir);
                int a = sys_open("/proc/1/status", O_RDONLY);
                if (a < 0 || svc3(61,0,0,0) < 0) sys_exit(3);
                int b = sys_open("/proc/1/status", O_RDONLY);
                for (int fd=a;fd<=b;fd++) {
                    char data[13]; int n;
                    while ((n=sys_read(fd,data,sizeof data))>0) sys_write(1,data,n);
                    if (n<0) sys_exit(4);
                    sys_close(fd);
                }
                sys_exit(0);
            }
        """)
        pid = self.spawn(code,entry)
        self.call("proc_run")
        self.assertEqual(self.wait(pid),0)
        text = self.stdout()
        self.assertEqual(text.count("Pid: 1\n"),2)
        for field in ("VmSize:", "VmRSS:"):
            before, after = [int(line.split()[1]) for line in text.splitlines()
                             if line.startswith(field)]
            self.assertEqual(after - before, 4)
        self.assertEqual(text.count("VmSwap: 0 kB"),2)

    def test_oom_kill_and_retry(self):
        def sleeper(pages):
            code, entry = compile_user(f"""
                void _start(void) {{
                    for (unsigned i=0;i<{pages};i++)
                        if (svc3(61,0,0,0)<0) sys_exit(91);
                    svc3(53,1000,0,0);
                    sys_exit(0);
                }}
            """)
            pid = self.spawn(code,entry)
            self.call("proc_run")
            return pid

        init = sleeper(20)
        smaller = sleeper(8)
        biggest = sleeper(13)
        code, entry = compile_user("""
            void _start(void) {
                int va=svc3(61,0,0,0);
                if (va<0) sys_exit(90);
                volatile unsigned *p=(void *)(uintptr_t)va;
                if (*p) sys_exit(92);
                *p=1;
                sys_exit(0);
            }
        """)
        pid = self.spawn(code,entry)
        held = []
        while self.call("page_free_count"):
            held.append(self.call("page_alloc"))
        self.call("proc_run")
        self.assertEqual(self.wait(biggest),137)
        self.assertEqual(self.wait(pid),0)
        self.call("proc_info_text",3,self.buf,208)
        self.assertIn(b"oom kills 1",bytes(self.cpu.mem_read(self.buf,208)))
        for pa in held: self.call("page_free",pa)
        self.cpu.mem_write(self.addr["uptime_ms"], (1001).to_bytes(4,"little"))
        self.call("proc_run")
        self.assertEqual(self.wait(init),0)
        self.assertEqual(self.wait(smaller),0)
        self.assertEqual(self.call("page_free_count"),self.initial_free_pages)

    def test_memory_accounts(self):
        def snapshot():
            n = self.call("memory_report",self.buf,512)
            self.assertTrue(0 < n < 512)
            lines = bytes(self.cpu.mem_read(self.buf,n)).decode().splitlines()
            rows = {name: (int(h),int(p)) for name,h,p in
                    (line.split() for line in lines[1:])}
            self.assertEqual(self.call("ram_usage_bytes",self.buf,self.buf+4),1)
            used = int.from_bytes(self.cpu.mem_read(self.buf,4),"little")
            self.assertEqual(sum(h+p for h,p in rows.values()),used)
            return rows
        before = snapshot()
        code,entry = compile_user("void _start(void) { sys_exit(0); }")
        pid = self.spawn(code,entry)
        live = snapshot()
        self.assertGreater(live["process"][0],before["process"][0])
        self.assertGreater(live["user"][1],before["user"][1])
        for k in ("pagetable","kstack"):
            self.assertEqual(live[k][1]-before[k][1],4096)
        self.call("proc_run")
        self.assertEqual(self.wait(pid),0)
        self.assertEqual(snapshot(),before)

    def test_heap_exhaustion(self):
        p = self.call("malloc", 64)
        self.assertTrue(p)
        self.cpu.mem_write(p, b"intact")
        held = []
        while (addr := self.call("malloc", 8192)):
            held.append(addr)
        self.assertTrue(held)
        self.assertEqual(self.call("calloc", 2, 8192), 0)
        self.assertEqual(self.call("realloc", p, 16384), 0)
        self.assertEqual(bytes(self.cpu.mem_read(p, 6)), b"intact")
        self.call("proc_info_text", 3, self.buf, 208)
        info = bytes(self.cpu.mem_read(self.buf, 208)).split(b"\0")[0]
        self.assertIn(b"heap failures 3", info)
        self.assertIn(b"last failed 16384 B", info)
        for addr in held:
            self.call("free", addr)
        q = self.call("realloc", p, 16384)
        self.assertTrue(q)
        self.assertEqual(bytes(self.cpu.mem_read(q, 6)), b"intact")
        self.call("free", q)

    def test_large_file_image_and_failed_load_rollback(self):
        elf=compile_user_elf(r"""
            static const unsigned char payload[320*1024] = {[320*1024-1]=90};
            void _start(void) {
                const volatile unsigned char *p=payload;
                sys_exit(p[0]==0 && p[320*1024-1]==90 ? 0 : 9);
            }
        """)
        self.assertGreater(len(elf),256*1024)
        address=self.call("malloc",len(elf))
        self.assertNotEqual(address,0)
        self.cpu.mem_write(address,elf)
        self.cpu.mem_write(self.buf,b"large\0")
        try:
            held=[]
            while self.call("page_free_count")>30:
                held.append(self.call("page_alloc"))
            before=self.call("page_free_count")
            fail=self.call("proc_create_elf_mem",address,len(elf),1,0xffffffff,self.buf)
            self.assertEqual(fail,0xfffffff4)
            self.assertEqual(self.call("page_free_count"),before)
            for pa in held: self.call("page_free",pa)
            pid=self.call("proc_create_elf_mem",address,len(elf),1,0xffffffff,self.buf)
            self.assertGreater(pid,0)
            self.call("proc_run")
            self.assertEqual(self.wait(pid),0)
            self.assertEqual(self.call("page_free_count"),self.initial_free_pages)
        finally:
            self.call("free",address)

    def test_large_elf_multiple_sections_and_reclamation(self):
        elf=compile_user_elf(r"""
            static volatile unsigned char data[1100*1024];
            void _start(void) {
                data[0]=17; data[sizeof(data)-1]=39;
                if (data[0]!=17 || data[sizeof(data)-1]!=39 ||
                    (uintptr_t)&data[sizeof(data)-1]<0x00500000u)
                    sys_exit(1);
                sys_exit(0);
            }
        """)
        self.cpu.mem_write(self.buf,elf)
        self.cpu.mem_write(self.buf+8192,b"large\0")
        p=self.call("proc_create_elf_mem",self.buf,len(elf),1,0xffffffff,self.buf+8192)
        self.assertGreater(p,0)
        for _ in range(4): self.call("proc_run")
        self.assertEqual(self.wait(p),0)
        self.assertEqual(self.call("page_free_count"),self.initial_free_pages)

    def test_two_user_procs_same_va_and_yield(self):
        code_a, ent_a = compile_user(
            r"""
            void _start(void) {
                char msg[4] = {'A', ':', (char)('0' + sys_getpid()), 0};
                sys_write(1, msg, 3);
                sys_yield();
                sys_write(1, "A2", 2);
                sys_exit(11);
            }
            """
        )
        code_b, ent_b = compile_user(
            r"""
            void _start(void) {
                char msg[4] = {'B', ':', (char)('0' + sys_getpid()), 0};
                sys_write(1, msg, 3);
                sys_exit(22);
            }
            """
        )
        p1 = self.spawn(code_a, ent_a)
        p2 = self.spawn(code_b, ent_b)
        self.call("proc_run")
        self.assertEqual(self.last_user_cpsr & 0x1F, 0x10)
        self.assertEqual(self.stdout(), "A:1B:2A2")
        self.assertEqual(self.wait(p1), 11)
        self.assertEqual(self.wait(p2), 22)
        self.assertEqual(self.call("page_free_count"), self.initial_free_pages)

    def test_mmu_isolation_data_abort_and_efault(self):
        bad_kernel_read, ent1 = compile_user(
            r"""
            void _start(void) {
                /* Must be rejected by SYS_WRITE before touching kernel RAM. */
                int rc = sys_write(1, (const void *)0x14000000u, 4);
                if (rc == -14)
                    sys_write(1, "efault:", 7);
                /* Direct USR read of SVC-only kernel RAM must Data Abort -> SIGSEGV. */
                volatile uint32_t v = *(volatile uint32_t *)0x14000000u;
                (void)v;
                sys_exit(0);
            }
            """
        )
        survivor, ent2 = compile_user(
            r"""
            void _start(void) {
                sys_write(1, "ok", 2);
                sys_exit(7);
            }
            """
        )
        p1 = self.spawn(bad_kernel_read, ent1)
        p2 = self.spawn(survivor, ent2)
        self.call("proc_run")
        self.assertIn((4, 0x10, USER_BASE), [(i, m, p & ~0xFFF) for i, m, p in self.intrs])
        self.assertEqual(self.stdout(), "efault:ok")
        self.assertEqual(self.wait(p1), 128 + 11)  # SIGSEGV
        self.assertEqual(self.wait(p2), 7)
        self.assertEqual(self.call("page_free_count"), self.initial_free_pages)

    def test_board_yield_returns_to_driver_loop(self):
        code, entry = compile_user(
            r"""
            void _start(void) {
                sys_write(1, "a", 1);
                sys_yield();
                sys_write(1, "b", 1);
                sys_exit(0);
            }
            """
        )
        pid = self.spawn(code, entry)
        # After emulated MMU setup select board dispatch, with a fixed
        # millisecond clock. No timer interrupt can cause this switch.
        self.cpu.mem_map(0x81003000, 0x1000)
        self.cpu.mem_write(self.addr["platform"], bytes(4))
        self.call("proc_run")
        self.assertEqual(self.stdout(), "a")
        self.call("proc_run")
        self.assertEqual(self.stdout(), "ab")
        self.assertEqual(self.wait(pid), 0)

    def test_timer_irq_preemption_and_sigkill(self):
        spinner, ent1 = compile_user(
            r"""
            void _start(void) {
                for (;;) ;
            }
            """
        )
        killer, ent2 = compile_user(
            r"""
            void _start(void) {
                sys_kill(1, 2); /* SIGINT */
                sys_write(1, "killed", 6);
                sys_exit(0);
            }
            """
        )
        self.irq_every = 40
        p1 = self.spawn(spinner, ent1)
        p2 = self.spawn(killer, ent2)
        for _ in range(20):
            self.call("proc_run")
        ticks = int.from_bytes(self.cpu.mem_read(self.addr["proc_ticks"], 4), "little")
        self.assertGreaterEqual(ticks, 1)
        self.assertEqual(self.stdout(), "killed")
        self.assertEqual(self.wait(p1), 128 + 2)  # SIGINT
        self.assertEqual(self.wait(p2), 0)
        self.assertEqual(self.call("page_free_count"), self.initial_free_pages)

    def test_sigaction_and_sigreturn(self):
        code, ent = compile_user(
            r"""
            static void on_sig(int sig) {
                char msg[5] = {'s', 'i', 'g', (char)('0' + sig), ':'};
                sys_write(1, msg, 5);
            }
            void _start(void) {
                sys_sigaction(2, on_sig, sig_restorer);
                sys_kill(sys_getpid(), 2);
                sys_write(1, "resumed", 7);
                sys_exit(5);
            }
            """
        )
        p = self.spawn(code, ent)
        self.call("proc_run")
        self.assertEqual(self.stdout(), "sig2:resumed")
        self.assertEqual(self.wait(p), 5)
        self.assertEqual(self.call("page_free_count"), self.initial_free_pages)

    def test_fd_fat_spawn_and_tmp_elf(self):
        child_elf = compile_user_elf(
            r"""
            void _start(void) {
                int fd = sys_open("/tmp/child.elf", O_RDONLY);
                if (fd == -1) {
                    if (sys_open("/sd/etc/vita.key", O_RDONLY) != -1 ||
                        svc3(31,0,0,0) != -1 || svc3(67,0,0,0) != -1 ||
                        svc3(46,0,0,0) != -1 || svc3(38,0,0,0) != -1 ||
                        svc3(4,3,0,0) != -1) sys_exit(98);
                    sys_write(1, "R", 1);
                    sys_exit(34);
                }
                if (fd < 0) sys_exit(99);
                sys_write(1, "C", 1);
                sys_exit(33);
            }
            """
        )
        writer, ent = compile_user(
            f"""
            static const unsigned char payload[] = {{{c_array(child_elf)}}};
            void _start(void) {{
                int fd = sys_open("/tmp/child.elf",
                                  O_WRONLY | O_CREAT | O_TRUNC);
                if (fd < 0) {{ sys_write(1, "o", 1); sys_exit(1); }}
                unsigned off = 0, total = sizeof payload;
                while (off < total) {{
                    unsigned left = total - off;
                    int n = sys_write(fd, payload + off, left > 256 ? 256 : left);
                    if (n <= 0) {{ sys_write(1, "w", 1); sys_exit(2); }}
                    off += (unsigned)n;
                }}
                if (sys_close(fd) != 0) {{ sys_write(1, "c", 1); sys_exit(3); }}
                fd = sys_open("/tmp/child.elf", O_RDONLY);
                unsigned char magic[4];
                if (fd < 0 || sys_read(fd, magic, 4) != 4) {{
                    sys_write(1, "r", 1); sys_exit(4);
                }}
                sys_close(fd);
                if (magic[0] != 0x7f || magic[1] != 'E' ||
                    magic[2] != 'L' || magic[3] != 'F') {{
                    sys_write(1, "m", 1); sys_exit(5);
                }}
                if (sys_open("/tmp/missing", O_RDONLY) != -2) {{
                    sys_write(1, "n", 1); sys_exit(6);
                }}
                sys_write(1, "W", 1);
                int pid = sys_spawn("/tmp/child.elf");
                if (pid < 0) {{ sys_write(1, "s", 1); sys_exit(7); }}
                int status = 0;
                if (sys_wait(pid, &status) != pid || status != 33) {{
                    sys_write(1, "e", 1); sys_exit(8);
                }}
                static const uint32_t attr[] = {{(uint32_t)"/tmp/child.elf", 0, 0, 0, 2}};
                pid = svc3(65,(uint32_t)attr,0,0);
                if (pid <= 0 || sys_wait(pid,&status) != pid || status != 34) sys_exit(9);
                sys_exit(0);
            }}
            """
        )
        pid = self.spawn(writer, ent)
        self.call("proc_run")
        self.assertEqual(self.stdout(), "WCR")
        self.assertEqual(self.wait(pid), 0)
        self.assertEqual(self.call("page_free_count") + self.call("ramdisk_bytes") // 4096,
                         self.initial_free_pages)

    def test_removed_shell_bridge_and_unknown_syscall(self):
        code, ent = compile_user(
            r"""
            void _start(void) {
                char out[8];
                if (svc3(15, 0, (uint32_t)out, sizeof out) != -38) {
                    sys_write(1, "1", 1); sys_exit(1);
                }
                if (svc3(99, 0, 0, 0) != -38) {
                    sys_write(1, "2", 1); sys_exit(2);
                }
                sys_write(1, "N", 1);
                sys_exit(0);
            }
            """
        )
        pid = self.spawn(code, ent)
        self.call("proc_run")
        self.assertEqual(self.stdout(), "N")
        self.assertEqual(self.wait(pid), 0)
        self.assertEqual(self.call("page_free_count"), self.initial_free_pages)

    def test_fd_flags_errors_and_bad_pipe(self):
        code, ent = compile_user(
            r"""
            static int eq(const char *a, const char *b, unsigned n) {
                for (unsigned i = 0; i < n; ++i)
                    if (a[i] != b[i]) return 0;
                return 1;
            }
            void _start(void) {
                int fd = sys_open("/tmp/flags.txt",
                                  O_WRONLY | O_CREAT | O_TRUNC | O_EXCL);
                if (fd < 0) { sys_write(1, "1", 1); sys_exit(1); }
                if (sys_write(fd, "ab", 2) != 2) { sys_write(1, "2", 1); sys_exit(2); }
                if (sys_close(fd) != 0) { sys_write(1, "3", 1); sys_exit(3); }
                if (sys_open("/tmp/flags.txt", O_WRONLY | O_CREAT | O_EXCL) != -17) {
                    sys_write(1, "4", 1); sys_exit(4);
                }
                fd = sys_open("/tmp/flags.txt", O_WRONLY | O_APPEND);
                if (fd < 0 || sys_write(fd, "cd", 2) != 2 || sys_close(fd) != 0) {
                    sys_write(1, "5", 1); sys_exit(5);
                }
                fd = sys_open("/tmp/flags.txt", O_RDONLY);
                if (fd < 0) { sys_write(1, "6", 1); sys_exit(6); }
                char buf[8];
                int n = sys_read(fd, buf, sizeof buf);
                if (n != 4 || !eq(buf, "abcd", 4)) { sys_write(1, "7", 1); sys_exit(7); }
                if (sys_write(fd, "x", 1) != -9) { sys_write(1, "8", 1); sys_exit(8); }
                if (sys_read(fd, buf, 0) != 0) { sys_write(1, "9", 1); sys_exit(9); }
                sys_close(fd);
                if (sys_open("/tmp/flags.txt", 3) != -22) { sys_write(1, "a", 1); sys_exit(10); }
                if (sys_open("/tmp/absent", O_RDONLY) != -2) { sys_write(1, "b", 1); sys_exit(11); }
                if (sys_pipe((int *)0x1000) != -14) { sys_write(1, "c", 1); sys_exit(12); }
                int fds[2];
                if (sys_pipe(fds) != 0 || fds[0] != 3 || fds[1] != 4) {
                    sys_write(1, "d", 1); sys_exit(13);
                }
                if (sys_read(fds[0], buf, 0) != 0) { sys_write(1, "e", 1); sys_exit(14); }
                sys_close(fds[0]);
                sys_close(fds[1]);
                sys_write(1, "K", 1);
                sys_exit(0);
            }
            """
        )
        pid = self.spawn(code, ent)
        self.call("proc_run")
        self.assertEqual(self.stdout(), "K")
        self.assertEqual(self.wait(pid), 0)
        self.assertEqual(self.call("page_free_count") + self.call("ramdisk_bytes") // 4096,
                         self.initial_free_pages)

    def test_pipe_blocking_and_inheritance(self):
        child_elf = compile_user_elf(
            r"""
            void _start(void) {
                sys_close(4);
                unsigned char buf[128];
                unsigned total = 0;
                for (;;) {
                    int n = sys_read(3, buf, sizeof buf);
                    if (n <= 0)
                        break;
                    total += (unsigned)n;
                }
                sys_write(1, total == 5000 ? "P" : "X", 1);
                sys_close(3);
                sys_exit(total == 5000 ? 42 : 1);
            }
            """
        )
        parent, ent = compile_user(
            f"""
            static const unsigned char payload[] = {{{c_array(child_elf)}}};
            static const unsigned char data[] = {{{c_array(bytes([0x41]) * 5000)}}};
            void _start(void) {{
                int fd = sys_open("/tmp/pipe.elf",
                                  O_WRONLY | O_CREAT | O_TRUNC);
                if (fd < 0) {{ sys_write(1, "o", 1); sys_exit(1); }}
                unsigned off = 0, total = sizeof payload;
                while (off < total) {{
                    unsigned left = total - off;
                    int n = sys_write(fd, payload + off, left > 256 ? 256 : left);
                    if (n <= 0) {{ sys_write(1, "w", 1); sys_exit(2); }}
                    off += (unsigned)n;
                }}
                sys_close(fd);
                int fds[2];
                if (sys_pipe(fds) != 0 || fds[0] != 3 || fds[1] != 4) {{
                    sys_write(1, "p", 1); sys_exit(3);
                }}
                int pid = sys_spawn("/tmp/pipe.elf");
                if (pid < 0) {{ sys_write(1, "s", 1); sys_exit(4); }}
                sys_close(fds[0]);
                unsigned sent = 0;
                while (sent < sizeof data) {{
                    int n = sys_write(fds[1], data + sent,
                                      sizeof data - sent > 1024 ? 1024
                                                                : sizeof data - sent);
                    if (n == -11) continue;
                    if (n <= 0) {{ sys_write(1, "w", 1); sys_exit(5); }}
                    sent += (unsigned)n;
                }}
                sys_close(fds[1]);
                int status = 0;
                if (sys_wait(pid, &status) != pid || status != 42) {{
                    sys_write(1, "e", 1); sys_exit(6);
                }}
                sys_write(1, "W", 1);
                sys_exit(0);
            }}
            """
        )
        pid = self.spawn(parent, ent)
        self.call("proc_run")
        self.assertEqual(self.stdout(), "PW")
        self.assertEqual(self.wait(pid), 0)
        self.assertEqual(self.call("page_free_count") + self.call("ramdisk_bytes") // 4096,
                         self.initial_free_pages)

    def test_exec_replaces_image(self):
        child_elf = compile_user_elf(
            r"""
            void _start(void) {
                sys_write(1, "X", 1);
                sys_exit(44);
            }
            """
        )
        runner, ent = compile_user(
            f"""
            static const unsigned char payload[] = {{{c_array(child_elf)}}};
            void _start(void) {{
                sys_write(1, "B", 1);
                int bad = sys_open("/tmp/bad.elf",
                                   O_WRONLY | O_CREAT | O_TRUNC);
                if (bad < 0) sys_exit(10);
                if (sys_write(bad, "notelf", 6) != 6) sys_exit(11);
                sys_close(bad);
                if (sys_exec("/tmp/bad.elf") != -22) sys_exit(12);
                if (sys_exec("/tmp/absent.elf") != -2) sys_exit(13);
                int fd = sys_open("/tmp/exec.elf",
                                  O_WRONLY | O_CREAT | O_TRUNC);
                if (fd < 0) sys_exit(1);
                unsigned off = 0, total = sizeof payload;
                while (off < total) {{
                    unsigned left = total - off;
                    int n = sys_write(fd, payload + off, left > 256 ? 256 : left);
                    if (n <= 0) sys_exit(2);
                    off += (unsigned)n;
                }}
                sys_close(fd);
                int rc = sys_exec("/tmp/exec.elf");
                sys_write(1, "F", 1);
                sys_exit(rc < 0 ? 3 : 4);
            }}
            """
        )
        pid = self.spawn(runner, ent)
        self.call("proc_run")
        self.assertEqual(self.stdout(), "BX")
        self.assertEqual(self.wait(pid), 44)
        self.assertEqual(self.call("page_free_count") + self.call("ramdisk_bytes") // 4096,
                         self.initial_free_pages)

    def test_spawn_exec_argument_bounds(self):
        code, ent = compile_user(
            r"""
            static int launch(unsigned syscall, const char *path, unsigned argc, const char **argv) {
                return svc3(syscall, (uint32_t)(uintptr_t)path, argc, (uint32_t)(uintptr_t)argv);
            }
            void _start(void) {
                const char *path = "/bin/echo";
                const char *ok[] = {"echo", "one", "two words", 0};
                const char *unterminated[] = {"echo", "non-null"};
                const char *badptr[] = {"echo", (const char *)(uintptr_t)0x14000000, 0};
                const char *nullarg[] = {0, 0};
                /* No terminating NUL before the next unmapped anonymous page.
                 * Keep the test data separate from the caller's real stack. */
                int page=svc3(61,0,0,0);
                if (page<0) sys_exit(22);
                volatile char *last = (volatile char *)(uintptr_t)(page+4095);
                *last = 'x';
                const char *badstr[] = {"echo", (const char *)last, 0};
                for (unsigned op = 12; op <= 14; op += 2) {
                    if (launch(op, path, 0x100000u, ok) != -7) sys_exit(31);
                    if (launch(op, path, 1, unterminated) != -22) sys_exit(32);
                    if (launch(op, path, 2, badptr) != -14) sys_exit(33);
                    if (launch(op, path, 1, nullarg) != -14) sys_exit(34);
                    if (launch(op, path, 1, (const char **)(uintptr_t)0x400001u) != -22) sys_exit(35);
                    if (launch(op, path, 2, (const char **)(uintptr_t)0x4ffffcu) != -14) sys_exit(36);
                    if (launch(op, path, 1, (const char **)(uintptr_t)0x14000000u) != -14) sys_exit(37);
                    if (launch(op, path, 2, badstr) != -14) sys_exit(38);
                }
                int pid = launch(12, path, 3, ok);
                int status = -1;
                if (pid <= sys_getpid() || sys_wait(pid, &status) != pid || status) sys_exit(23);
                ok[1] = "exec";
                ok[2] = "same PID";
                launch(14, path, 3, ok);
                sys_exit(24);
            }
            """
        )
        pid = self.spawn(code, ent)
        self.call("proc_run")
        self.assertEqual(self.wait(pid), 0)
        self.assertEqual(self.stdout(), "one two wordsexec same PID")
        self.assertEqual(self.call("page_free_count"), self.initial_free_pages)

    def test_blocked_syscall_signal_and_eintr(self):
        child_elf = compile_user_elf(
            r"""
            static void on_sig(int sig) {
                (void)sig;
                sys_write(1, "S", 1);
            }
            void _start(void) {
                sys_sigaction(2, on_sig, sig_restorer);
                sys_write(1, "R", 1);
                char c;
                int rc = sys_read(3, &c, 1);
                if (rc != -4) { sys_write(1, "?", 1); sys_exit(1); }
                sys_write(1, "E", 1);
                sys_exit(5);
            }
            """
        )
        parent, ent = compile_user(
            f"""
            static const unsigned char payload[] = {{{c_array(child_elf)}}};
            void _start(void) {{
                int fds[2];
                if (sys_pipe(fds) != 0) sys_exit(1);
                int fd = sys_open("/tmp/sig.elf",
                                  O_WRONLY | O_CREAT | O_TRUNC);
                if (fd < 0) sys_exit(2);
                unsigned off = 0, total = sizeof payload;
                while (off < total) {{
                    unsigned left = total - off;
                    int n = sys_write(fd, payload + off, left > 256 ? 256 : left);
                    if (n <= 0) sys_exit(3);
                    off += (unsigned)n;
                }}
                sys_close(fd);
                int pid = sys_spawn("/tmp/sig.elf");
                if (pid < 0) sys_exit(4);
                sys_yield();
                if (sys_kill(pid, 2) != 0) sys_exit(5);
                int status = 0;
                if (sys_wait(pid, &status) != pid || status != 5) {{
                    sys_write(1, "W", 1); sys_exit(6);
                }}
                sys_close(fds[0]);
                sys_close(fds[1]);
                sys_write(1, "D", 1);
                sys_exit(0);
            }}
            """
        )
        pid = self.spawn(parent, ent)
        self.call("proc_run")
        self.assertEqual(self.stdout(), "RSED")
        self.assertEqual(self.wait(pid), 0)
        self.assertEqual(self.call("page_free_count") + self.call("ramdisk_bytes") // 4096,
                         self.initial_free_pages)

    def test_sigkill_unblockable_preemption(self):
        victim, ent1 = compile_user(
            r"""
            static void on_sig(int sig) { (void)sig; }
            void _start(void) {
                if (sys_sigaction(9, on_sig, sig_restorer) == -22)
                    sys_write(1, "rej", 3);
                for (;;) ;
            }
            """
        )
        killer, ent2 = compile_user(
            r"""
            void _start(void) {
                sys_kill(1, 9);
                sys_write(1, "kill", 4);
                sys_exit(0);
            }
            """
        )
        self.irq_every = 40
        p1 = self.spawn(victim, ent1)
        p2 = self.spawn(killer, ent2)
        for _ in range(20):
            self.call("proc_run")
        self.assertEqual(self.stdout(), "rejkill")
        self.assertEqual(self.wait(p1), 128 + 9)
        self.assertEqual(self.wait(p2), 0)
        self.assertEqual(self.call("page_free_count"), self.initial_free_pages)


if __name__ == "__main__":
    unittest.main()
