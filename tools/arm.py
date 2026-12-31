"""Run PiOS ARM code with a virtual keypad, LCD, clock and L2CAP peer."""

import os
import subprocess
from pathlib import Path

from bridge import Session, clock_request
from arm_faults import translation_address
from diagnostics import LOGGER, fault
from storage import SECTOR, Card
from unicorn import (
    UC_ARCH_ARM,
    UC_HOOK_CODE,
    UC_HOOK_BLOCK,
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
    def __init__(self, sd_path=None, *, auto_tmp=False, direct=False, build=None, block_clock=False, native_clock=True, legacy_session=True):
        build = Path(build if build is not None else os.environ.get("PIOS_ARM_BUILD", "build"))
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
        self.overlay_plane = None
        self.display_source = None
        self.lines = []
        self.pending_lines = []
        # Instruction-count clock models a complete hardware timeslice, not a syscall.
        self.irq_every = 120000
        self.user_steps = 0
        self.pf = self.df = self.unknown = 0
        cpu.hook_add(UC_HOOK_INTR, self.on_intr)
        # Keep exact slices for tests; in the GUI a native callback provides
        # the same clock, with the cheaper Python block estimate as fallback.
        limit = USER_BASE + 0x400000 - 1
        self.native_clock = None
        if block_clock and native_clock:
            from arm_clock import attach

            self.native_clock = attach(cpu, USER_BASE, limit)
        if self.native_clock is None:
            hook, clock = (UC_HOOK_BLOCK, self.on_user_block) if block_clock else (UC_HOOK_CODE, self.on_user)
            cpu.hook_add(hook, clock, None, USER_BASE, limit)
        self.service_clock = None
        self.service_steps = 0
        self.service_irq_every = 200_000
        self.service_batched = "ssh_budget_ms" in self.addr
        begin = self.addr.get("__ssh_slice_begin", 0)
        end = self.addr.get("__ssh_slice_end", 0)
        if begin < end and "proc_ssh_step" in self.addr:
            if native_clock:
                from arm_clock import attach
                self.service_clock = attach(cpu, begin, end - 1, service=True)
            if self.service_clock is not None:
                self.service_clock.state.every = self.service_irq_every
            else:
                cpu.hook_add(UC_HOOK_BLOCK, self.on_service_block, None, begin, end - 1)
        pc = self.addr["log_commit"]
        cpu.hook_add(UC_HOOK_CODE, self.trace_log, None, pc, pc)
        pc = self.addr["line_at"]
        cpu.hook_add(UC_HOOK_CODE, self.capture_line, None, pc, pc)
        if "boot_line" in self.addr:
            pc = self.addr["boot_line"]
            cpu.hook_add(UC_HOOK_CODE, self.capture_line, 5, pc, pc)
        if "lcd_submit" in self.addr:
            pc = self.addr["refresh"]
            cpu.hook_add(UC_HOOK_CODE, self.begin_refresh, None, pc, pc)
        for name in (
            "media_open",
            "media_read",
            "media_write",
            "media_close",
            "nv_map",
            "sys_event",
            "red_down",
            "lcd_submit" if "lcd_submit" in self.addr else "present",
            "brightness",
            "radio",
        ):
            pc = self.addr[name]
            cpu.hook_add(UC_HOOK_CODE, self.device, name, pc, pc)
        self.session = None
        if legacy_session and "loop_start" not in self.addr and {"remote_init", "remote_send"} <= self.addr.keys():
            pc = self.addr["remote_send"]
            cpu.hook_add(UC_HOOK_CODE, self.device, "remote_send", pc, pc)
            self.session = Session(os.urandom(32))
        elif direct:
            raise ValueError("This firmware does not include the legacy direct transport")
        # Run the same ARM allocator and board reservation as the SDK entry.
        self.put(self.addr["platform"], 1)
        begin = self.addr["__bss_end"]
        size = self.call("app_mem_reserve", begin, 0x143FC000 - begin)
        if not size:
            raise RuntimeError("RAM layout rejected")
        self.call("_malloc_init", begin, size)
        self.buffer = self.call("malloc", 1600 if "loop_start" in self.addr else 512)
        if "console_boot_begin" in self.addr:
            self.call("console_boot_begin")
        self.call("proc_init")
        if auto_tmp:
            self.call("fstab_boot")
        if self.session is not None:
            cpu.mem_write(self.buffer, self.session.key)
            if direct:
                if not self.call("remote_direct", self.buffer):
                    raise ValueError("direct login unavailable")
            else:
                self.call("remote_init", self.buffer)
                self.command(clock_request())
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

    def on_user_block(self, cpu, addr, size, user):
        if not self.irq_every:
            return
        cpsr = cpu.reg_read(UC_ARM_REG_CPSR)
        if (cpsr & 0x9F) != 0x10:
            return
        previous = self.user_steps
        # Thumb BL spans two halfwords; this is intentionally an estimate.
        # Inject at the next block boundary after crossing the slice.
        self.user_steps += max(1, size // (2 if cpsr & 0x20 else 4))
        if previous // self.irq_every != self.user_steps // self.irq_every:
            cpu.mem_write(0x8100000C, (5).to_bytes(4, "little"))
            self.on_intr(cpu, 5, None)

    def on_service_block(self, cpu, addr, size, user):
        cpsr = cpu.reg_read(UC_ARM_REG_CPSR)
        if (cpsr & 0x9F) != 0x1F:
            return
        previous = self.service_steps
        self.service_steps += max(1, size // (2 if cpsr & 0x20 else 4))
        if previous // self.service_irq_every != self.service_steps // self.service_irq_every:
            cpu.mem_write(0x8100000C, (5).to_bytes(4, "little"))
            self.on_intr(cpu, 5, None)

    @property
    def fix_count(self):
        return self.pf + self.df

    def on_intr(self, cpu, intno, user):
        cpsr = cpu.reg_read(UC_ARM_REG_CPSR)
        pc = cpu.reg_read(UC_ARM_REG_PC)
        if intno in (3, 4) and cpsr & 31 == 16:
            va = translation_address(cpu, intno, pc, cpsr)
            # INTR preempts Unicorn's exception entry. Clear a previous
            # fault status when no new translation fault can be proven.
            cpu.cpr_write(15, 0, 5, 0, int(intno == 3), 0, False,
                          7 if va is not None else 0)
            if intno == 4:
                cpu.cpr_write(15, 0, 6, 0, 0, 0, False, va or 0)
            if va is None:
                self.unknown += 1
                LOGGER.debug("unclassified user abort %s at %#x", intno, pc)
            elif intno == 3:
                self.pf += 1
            else:
                self.df += 1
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
        try:
            if self.service_clock is not None:
                self.service_clock.close()
                self.service_clock = None
            if self.native_clock is not None:
                self.native_clock.close()
                self.native_clock = None
        finally:
            self.card.close()

    def sector_ranges(self, ptr, writable):
        """Translate a FatFs sector, including direct I/O into user buffers.

        Unicorn's Python memory API uses physical addresses. Walk the same
        coarse table and small pages as arch/arm/mmu.c, splitting at 4 KiB.
        """
        if BASE <= ptr <= BASE + (4 << 20) - SECTOR:
            return [(ptr, SECTOR)]
        if not USER_BASE <= ptr <= USER_BASE + (4 << 20) - SECTOR:
            raise ValueError("sector pointer out of range")

        def word(addr):
            if not BASE <= addr <= BASE + (4 << 20) - 4:
                raise ValueError("invalid page table")
            return int.from_bytes(self.cpu.mem_read(addr, 4), "little")

        table = word(self.addr["kernel_ttb"])
        spans = []
        left = SECTOR
        while left:
            entry = word(table + (ptr >> 20) * 4)
            if entry & 3 != 1:
                raise ValueError("unmapped user section")
            pte = word((entry & ~1023) + ((ptr >> 12) & 255) * 4)
            if pte & 3 != 2 or (pte & 0xff0) not in ((0xff0,) if writable else (0xaa0, 0xff0)):
                raise ValueError("inaccessible user page")
            pa = (pte & ~4095) + (ptr & 4095)
            n = min(left, 4096 - (ptr & 4095))
            if not BASE <= pa <= BASE + (4 << 20) - n:
                raise ValueError("unmapped RAM")
            spans.append((pa, n))
            ptr += n
            left -= n
        return spans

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
            elif name == "media_read":
                spans = self.sector_ranges(ptr, True)
                data = self.card.read(lba)
                for addr, n in spans:
                    self.cpu.mem_write(addr, data[:n])
                    data = data[n:]
            elif name == "media_write":
                spans = self.sector_ranges(ptr, False)
                self.card.write(lba, b"".join(self.cpu.mem_read(addr, n) for addr, n in spans))
        except (OSError, ValueError) as exc:
            fault(name, exc)
            return 0 if name in ("nv_map", "media_open") else -1
        return 0

    def put(self, addr, n):
        self.cpu.mem_write(addr, n.to_bytes(4, "little"))

    def begin_refresh(self, cpu, pc, size, user):
        self.pending_lines.clear()

    def capture_line(self, cpu, pc, size, user):
        # Observe the actual ARM draw calls, letting them run normally.
        x, y, ptr, color = (
            cpu.reg_read(r)
            for r in (UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3)
        )
        text = bytes(cpu.mem_read(ptr, (160 - x) // (user or 6))).split(b"\0", 1)[0]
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
        if name in ("present", "lcd_submit"):
            plane = 0
            self.overlay_plane = None
            if name == "lcd_submit":
                self.display_source = bytes(cpu.mem_read(arg, 40960))
                plane = cpu.reg_read(UC_ARM_REG_R2)
            if plane:
                from struct import unpack

                ptr, x, y, w, h = unpack("<5I", cpu.mem_read(plane, 20))
                self.overlay_plane = x, y, w, h, bytes(cpu.mem_read(ptr, 2 * w * h))
            self.lines, self.pending_lines = self.pending_lines, []
            self.cursor_x = int.from_bytes(
                cpu.mem_read(self.addr["cursor_x"], 4), "little", signed=True
            )
            self.frames += 1
        cpu.reg_write(UC_ARM_REG_R0, ret)
        cpu.reg_write(UC_ARM_REG_PC, cpu.reg_read(UC_ARM_REG_LR))

    def call(self, name, *args, instruction_limit=None):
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
        if instruction_limit is None:
            instruction_limit = 400_000_000 if name == 'schedule' and 'loop_start' in self.addr else 20_000_000
        native = self.native_clock
        if self.service_batched and name == "schedule":
            # Real hardware uses a timer deadline. Calibrate the simulated
            # budget separately; retain tighter guest display cadence.
            graphics = any(cpu.mem_read(self.addr["fb_owner"], 4))
            self.service_irq_every = 325_000 if graphics else 800_000
            if self.service_clock is not None:
                self.service_clock.state.every = self.service_irq_every
        if native is not None:
            native.state.every = self.irq_every
            native.state.steps = self.user_steps
        try:
            cpu.emu_start(self.addr[name] | 1, EXIT, count=instruction_limit)
        finally:
            if native is not None:
                self.user_steps = native.state.steps
        if native is not None and native.state.error:
            raise RuntimeError(f"Unicorn native clock error: {native.state.error}")
        if self.service_clock is not None and self.service_clock.state.error:
            raise RuntimeError(f"Unicorn SSH service clock error: {self.service_clock.state.error}")
        if cpu.reg_read(UC_ARM_REG_PC) != EXIT:
            raise RuntimeError("ARM timeout: " + name)
        return cpu.reg_read(UC_ARM_REG_R0)

    def packet(self, data):
        if self.session is None:
            raise RuntimeError("This firmware uses SSH, not the legacy remote transport")
        self.cpu.mem_write(self.buffer, data)
        self.reply = b""
        self.call("remote_enqueue", self.buffer, len(data))
        now = int.from_bytes(self.cpu.mem_read(self.addr["uptime_ms"], 4), "little")
        self.call("schedule", now)
        return self.reply

    def command(self, command):
        if self.session is None:
            raise RuntimeError("This firmware uses SSH, not the legacy remote transport")
        return self.session.unpack(self.packet(self.session.pack(command)))

    def pixels(self):
        return self.cpu.mem_read(self.addr["pixels"], 40960)

    def display_pixels(self):
        pixels = self.display_source if self.display_source is not None else self.pixels()
        if self.overlay_plane:
            pixels = bytearray(pixels)
            x, y, w, h, plane = self.overlay_plane
            for row in range(h):
                start = ((y + row) * 128 + x) * 2
                pixels[start:start + 2 * w] = plane[2 * w * row:2 * w * (row + 1)]
        return pixels
