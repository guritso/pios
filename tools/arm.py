"""Run PiOS ARM code with a virtual keypad, LCD, clock and L2CAP peer."""

import os
import subprocess
from pathlib import Path

from bridge import Session, clock_request
from diagnostics import LOGGER, fault
from storage import SECTOR, Card
from unicorn import (
    UC_ARCH_ARM,
    UC_HOOK_CODE,
    UC_HOOK_INTR,
    UC_MODE_THUMB,
    UC_PROT_READ,
    Uc,
)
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

BASE = 0x14000000
EXIT = BASE + 0x300000
USER_BASE = 0x00400000


class Vita:
    def __init__(self, sd_path=None, *, auto_tmp=False, direct=False, build='build'):
        self.card = Card(sd_path)
        self.flash = 0
        table = subprocess.check_output(
            ["llvm-nm", "--defined-only", str(Path(build) / "arm/pios.elf")], text=True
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
            BASE, (Path(build) / "pios.bin").read_bytes()[: self.addr["__image_size"]]
        )
        self.events = []
        self.power_pressed = False
        self.light = 55
        self.frames = 0
        self.lines = []
        self.pending_lines = []
        # Instruction-count clock models a complete hardware timeslice, not a syscall.
        self.irq_every = 120000
        self.user_steps = 0
        cpu.hook_add(UC_HOOK_INTR, self.on_intr)
        cpu.hook_add(UC_HOOK_CODE, self.on_user, None, USER_BASE, USER_BASE + 0x100000)
        pc = self.addr["log_commit"]
        cpu.hook_add(UC_HOOK_CODE, self.trace_log, None, pc, pc)
        pc = self.addr["line_at"]
        cpu.hook_add(UC_HOOK_CODE, self.capture_line, None, pc, pc)
        for name in (
            "media_open",
            "media_read",
            "media_write",
            "media_close",
            "nv_map",
            "sys_event",
            "red_down",
            "present",
            "brightness",
            "radio",
            "remote_send",
        ):
            pc = self.addr[name]
            cpu.hook_add(UC_HOOK_CODE, self.device, name, pc, pc)
        # Run the same ARM allocator and board reservation as the SDK entry.
        self.put(self.addr["platform"], 1)
        begin = self.addr["__bss_end"]
        size = self.call("app_mem_reserve", begin, 0x143FC000 - begin)
        if not size:
            raise RuntimeError("RAM layout rejected")
        self.call("_malloc_init", begin, size)
        self.buffer = self.call("malloc", 1600 if "loop_start" in self.addr else 512)
        self.call("proc_init")
        if auto_tmp:
            self.call("fstab_boot")
        self.session = Session(os.urandom(32))
        cpu.mem_write(self.buffer, self.session.key)
        if "loop_start" in self.addr:
            pass  # Test NIC bypasses legacy remote authentication.
        elif direct:
            if not self.call("remote_direct", self.buffer):
                raise ValueError("direct login unavailable")
        else:
            self.call("remote_init", self.buffer)
            self.command(clock_request())
        for msg in (
            "PiOS 0.1  ARM926",
            "VITA IV  160x128",
            "help   # enter",
            "* erase  2-9 abc",
        ):
            cpu.mem_write(self.buffer, msg.encode() + b"\0")
            self.call("output", self.buffer)
        self.call("refresh")

    def on_user(self, cpu, addr, size, user):
        if not self.irq_every:
            return
        cpsr = cpu.reg_read(UC_ARM_REG_CPSR)
        if (cpsr & 0x9F) != 0x10:
            return
        self.user_steps += 1
        if self.user_steps % self.irq_every == 0:
            cpu.mem_write(0x8100000C, (5).to_bytes(4, "little"))
            self.on_intr(cpu, 5, None)

    def on_intr(self, cpu, intno, user):
        cpsr = cpu.reg_read(UC_ARM_REG_CPSR)
        pc = cpu.reg_read(UC_ARM_REG_PC)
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
            raise RuntimeError(f"Unexpected CPU exception {intno}")

    def trace_log(self, cpu, pc, size, user):
        ptr = cpu.reg_read(UC_ARM_REG_R0)
        record = bytes(cpu.mem_read(ptr, 88)).split(b"\0", 1)[0]
        LOGGER.info("ARM %s", record.decode("ascii", errors="replace"))

    def close(self):
        self.card.close()

    def storage(self, name, lba, ptr):
        try:
            if name == "nv_map":
                if not self.flash:
                    path = Path("backup/leitura1.bin")
                    if path.stat().st_size != 4 << 20:
                        return 0
                    data = path.read_bytes()
                    if len(data) != 4 << 20:
                        return 0
                    self.cpu.mem_map(0x10000000, len(data), UC_PROT_READ)
                    self.cpu.mem_write(0x10000000, data)
                    self.flash = 0x10000000
                return self.flash
            if name == "media_open":
                return self.card.open()
            if name == "media_close":
                self.card.close()
            elif not BASE <= ptr <= BASE + (4 << 20) - SECTOR:
                return -1
            elif name == "media_read":
                self.cpu.mem_write(ptr, self.card.read(lba))
            elif name == "media_write":
                self.card.write(lba, bytes(self.cpu.mem_read(ptr, SECTOR)))
        except (OSError, ValueError) as exc:
            fault(name, exc)
            return 0 if name in ("nv_map", "media_open") else -1
        return 0

    def put(self, addr, n):
        self.cpu.mem_write(addr, n.to_bytes(4, "little"))

    def capture_line(self, cpu, pc, size, user):
        # Observe the actual ARM draw calls, letting them run normally.
        x, y, ptr, color = (
            cpu.reg_read(r)
            for r in (UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3)
        )
        text = bytes(cpu.mem_read(ptr, (160 - x) // 6)).split(b"\0", 1)[0]
        if text:
            self.pending_lines.append((x, y, text.decode("ascii"), color))

    def device(self, cpu, pc, size, name):
        arg = cpu.reg_read(UC_ARM_REG_R0)
        ret = 0
        if name.startswith("media_") or name == "nv_map":
            ret = self.storage(name, arg, cpu.reg_read(UC_ARM_REG_R1))
        if name == "red_down":
            ret = int(self.power_pressed)
        if name == "sys_event":
            if self.events:
                key = self.events.pop(0)
                ret = int(key < 0)  # Negative codes model EVENT_KEYUP.
                self.put(arg, abs(key))
            else:
                ret = 2
        if name == "remote_send":
            self.reply = bytes(cpu.mem_read(arg, cpu.reg_read(UC_ARM_REG_R1)))
            ret = 1
        if name == "brightness":
            self.light = arg
        if name == "present":
            self.lines, self.pending_lines = self.pending_lines, []
            self.cursor_x = int.from_bytes(
                cpu.mem_read(self.addr["cursor_x"], 4), "little", signed=True
            )
            self.frames += 1
        cpu.reg_write(UC_ARM_REG_R0, ret)
        cpu.reg_write(UC_ARM_REG_PC, cpu.reg_read(UC_ARM_REG_LR))

    def call(self, name, *args):
        cpu = self.cpu
        sp = BASE + 0x3BFFF0
        cpu.reg_write(UC_ARM_REG_SP, sp)
        cpu.reg_write(UC_ARM_REG_LR, EXIT | 1)
        regs = (UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3)
        for i, value in enumerate(args):
            if i < len(regs):
                cpu.reg_write(regs[i], value)
            else:
                cpu.mem_write(sp + 4 * (i - 4), value.to_bytes(4, "little"))
        cpu.emu_start(self.addr[name] | 1, EXIT, count=400_000_000 if name == 'loop_io' else 20_000_000)
        if cpu.reg_read(UC_ARM_REG_PC) != EXIT:
            raise RuntimeError("ARM timeout: " + name)
        return cpu.reg_read(UC_ARM_REG_R0)

    def packet(self, data):
        self.cpu.mem_write(self.buffer, data)
        self.reply = b""
        self.call("remote_enqueue", self.buffer, len(data))
        now = int.from_bytes(self.cpu.mem_read(self.addr["uptime_ms"], 4), "little")
        self.call("schedule", now)
        return self.reply

    def command(self, command):
        return self.session.unpack(self.packet(self.session.pack(command)))

    def pixels(self):
        return self.cpu.mem_read(self.addr["pixels"], 40960)
