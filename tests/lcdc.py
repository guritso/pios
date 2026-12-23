"""ARM display path with synthetic LCDC registers and completion latch."""
import sys
from struct import pack, unpack
from pathlib import Path
from unicorn import UC_HOOK_CODE, UC_HOOK_MEM_WRITE
from unicorn.arm_const import UC_ARM_REG_CPSR, UC_ARM_REG_LR, UC_ARM_REG_PC
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
from arm import Vita

v = Vita()
c = v.cpu
base = 0x20d00000
lcm = 0x20800000
panel = 0x60000000
c.mem_map(base, 4096)
c.mem_map(lcm, 4096)
c.mem_map(panel, 4096)
c.mem_map(panel + 0x20000, 4096)  # 8080 data aperture
c.mem_map(0x81003000, 4096)
c.mem_map(0x20500000, 12288)
cleaned, commands, modes = [], [], []

def capture_write(cpu, access, addr, size, value, output):
    output.append(value)

c.hook_add(UC_HOOK_MEM_WRITE, capture_write, modes, lcm + 0x10, lcm + 0x13)
c.hook_add(UC_HOOK_MEM_WRITE, capture_write, commands, panel, panel + 1)
# Real ARM32 vendor structure, little-endian. Vita() boots the emulated
# console without doing hardware probing/configuration, so supply the
# known chip/profile, dimensions and the initialized parallel bus address.
sysdata = v.addr["sys_data"]
v.put(sysdata + 4, 0x65620001)
c.mem_write(sysdata + 8, pack("<4H", 128, 160, 128, 160))
c.mem_write(sysdata + 0x11c, b"\x01")  # SDK page_reset (runtime ignores it).
v.put(sysdata + 0x124, 0x009106)  # Different compatible-size panel.
setup = v.addr.get("lcd_setup")
v.put(v.addr["lcd_setup.1"] if setup is None else setup + 4, panel)
def clean(cpu, addr, size, data):
    cleaned.append(addr)
    cpu.reg_write(UC_ARM_REG_PC, cpu.reg_read(UC_ARM_REG_LR))

pc = v.addr['clean_dcache']
c.hook_add(UC_HOOK_CODE, clean, None, pc, pc)
v.put(v.addr['platform'], 0)

def submit(text):
    c.mem_write(v.buffer, text + b'\0')
    v.call('output', v.buffer)
    v.call('refresh')

def word(offset):
    return int.from_bytes(c.mem_read(base + offset, 4), 'little')

frames_before = v.frames
submit(b'unknown panel uses line mode')
assert v.frames > frames_before and not cleaned and not modes and not commands
v.put(sysdata + 0x124, 0x7c89f0)
assert v.call("display_mode", 0) == 1
assert v.call("display_mode", 3) == 3
v.put(lcm, 2)
submit(b'first frame')
assert not cleaned and not modes and not commands
v.put(lcm, 0)
v.call("refresh")
assert not cleaned and modes == [1] and commands == [0x2c]
v.put(lcm, 2)
v.call("refresh")
assert not cleaned and modes == [1] and commands == [0x2c]
v.put(lcm, 0)
v.call("refresh")
assert modes == [1, 0x28] and commands == [0x2c]
assert word(0) & 8 and word(0x110) & 1
addr = word(0x24) << 2
assert addr == v.addr['pixels'] and addr % 32 == 0
first = c.mem_read(addr, 40960)
submit(b'second frame')
assert c.mem_read(addr, 40960) == first and len(cleaned) == 1
v.put(base + 0x11c, 1)
v.put(base + 0x114, 0)
v.put(lcm, 2)
v.call('refresh')
assert word(0x110) == 1 and word(0x114) == 0 and word(0x11c) == 1
assert len(cleaned) == 1 and word(0x24) << 2 == addr
assert c.mem_read(addr, 40960) == first
v.put(lcm, 0)
v.call('refresh')
assert word(0x114) == 1 and len(cleaned) == 2
assert commands == [0x2c] and modes == [1, 0x28]
second = word(0x24) << 2
assert second == v.addr['scan_pixels'] and second != addr
assert c.mem_read(addr, 40960) == first
assert c.mem_read(second, 40960) != first
# Model write-one-to-clear, which Unicorn's mapped RAM cannot do.
v.put(base + 0x11c, 0)
submit(b'third frame')
assert word(0x24) << 2 == second and len(cleaned) == 2
v.put(base + 0x11c, 1)
v.call('refresh')
assert word(0x24) << 2 == addr and len(cleaned) == 3
# Drive real LCDC submissions (production symbols, synthetic registers).
# The ARM emulator models the completion bit and timeout clock here; it does
# not simulate the panel's scan rate.
timer = 0x8100300c
raw = base + 0x11c
intc, irq22 = 0x80000000, 1 << 22
assert int.from_bytes(c.mem_read(intc + 8, 4), 'little') & irq22
admin = v.buffer + 256
def read_words(addr, n):
    return unpack("<" + "I" * n, c.mem_read(addr, 4 * n))

def field(name):
    return read_words(v.addr[name], 1)[0]

def timing():
    v.call("display_timing_read", admin)
    return read_words(admin, 8)

def scene_stats():
    v.call("display_status_read", admin)
    return read_words(admin, 7)

def complete(ms, routed=True, via_trap=False):
    v.put(timer, ms)
    if routed:
        v.put(raw, 0)  # W1C from the previous submit is not modelled by mapped RAM.
        assert not v.call("display_irq"), "unrelated interrupt without LCD DONE"
        v.put(raw, 1)
        v.put(intc, irq22)
        v.put(lcm, 2)
        before = timing()
        if via_trap:
            injected = []
            def enter_irq(cpu, addr, size, _):
                if not injected and cpu.reg_read(UC_ARM_REG_CPSR) & 0x9f == 0x10:
                    injected.append(addr)
                    v.put(0x8100000c, 0)  # The timer is not the IRQ source.
                    v.on_intr(cpu, 5, None)
            hook = c.hook_add(UC_HOOK_CODE, enter_irq, None, 0x00400000, 0x007fffff)
            c.mem_write(v.buffer+1024, b"pwd\0")
            v.call("shell_service", 0, v.buffer+1024, v.buffer+1280)
            c.hook_del(hook)
            assert injected, "IRQ must enter through the user-mode exception vector"
        else:
            assert v.call("display_irq") == 1
        assert not v.call("display_irq"), "duplicate IRQ must not count twice"
        assert word(0x110) == 0 and word(0x114) == 1
        assert int.from_bytes(c.mem_read(intc + 12, 4), 'little') == irq22
        # Emulate INTC falling and the W1C behavior absent on Unicorn's RAM.
        v.put(intc, 0)
        v.put(raw, 0)
        v.call("refresh")
        assert timing()[3] == before[3], "IRQ must not release a busy bus"
        v.put(lcm, 0)
        v.call("refresh")
        assert timing()[3] == before[3] + 1
    else:
        v.put(raw, 1)
        v.call("refresh")
        v.put(raw, 0)

def write_frame(data):
    # fb_write normally performs the same handoff after rotating a syscall
    # buffer; the user-mode overlay test exercises that userspace ABI.
    target = field("back")
    c.mem_write(target, data)
    v.put(v.addr["base_on_front"], 0)
    v.put(v.addr["pending_frame"], 1)
    v.call("refresh")
    return target

packet_buf = v.call("malloc", 5136)
assert packet_buf
def packet(x=0, y=0, w=0, h=0, pixels=b"", reserved=0):
    return pack("<6HI", 1, 1, x, y, w, h, reserved) + pixels

def draw_overlay(data):
    if data:
        c.mem_write(packet_buf, data)
    return v.call("overlay_write", packet_buf, len(data))

complete(5, via_trap=True)
records = bytes(c.mem_read(v.addr["records"], 64 * 88))
assert b"lcd LCDC IRQ22 completion" in records
# An overlay on an unchanged console reuses the retired front, down to
# the original console bytes. Closing during DMA schedules, not mutates.
console_front = word(0x24) << 2
console_frame = bytes(c.mem_read(console_front, 40960))
where = (20 * 128 + (127 - 20)) * 2
color = bytes(p ^ 255 for p in console_frame[where:where + 2])
assert v.call("overlay_open", 777) == 0
assert draw_overlay(packet(20, 20, 1, 1, color)) == 18
v.call("refresh")
assert word(0x24) << 2 == console_front
assert bytes(c.mem_read(console_front, 40960)) == console_frame[:where] + color + console_frame[where + 2:]
v.call("overlay_close")
v.call("refresh")
assert bytes(c.mem_read(console_front + where, 2)) == color
complete(7)
assert word(0x24) << 2 == console_front
assert bytes(c.mem_read(console_front, 40960)) == console_frame
complete(8, routed=False)
baseline = timing()
assert baseline[:5] == (1, 2, 7, 7, 0)  # Includes the two line-mode draws.
v.put(v.addr["fb_owner"], 900)
assert v.call("overlay_open", 998) == 0
block = packet(8, 11, 5, 3, b"\x1f\x00" * 15)
assert draw_overlay(block) == len(block)
v.put(timer, 10)
red = b"\x00\xf8" * (160 * 128)
green = b"\xe0\x07" * (160 * 128)
front = write_frame(red)
assert word(0x24) << 2 == front, "a composited frame should also flip, not copy"
assert scene_stats()[2] == 0 and timing()[2:4] == (baseline[2] + 1, baseline[3])
addr, x, y, w, h = read_words(v.addr["last_plane"], 5)
assert (w, h) == (3, 5)
composed = bytes(c.mem_read(front, 40960))
offset = (y * 128 + x) * 2
assert composed[:offset] == red[:offset] and composed[offset:offset + 2] != red[offset:offset + 2]
cap = v.call("malloc", 40960)
assert cap
assert v.call("display_capture", cap) == 0
logical_offset = (y + (127 - x) * 160) * 2
assert bytes(c.mem_read(cap + logical_offset, 2)) == composed[offset:offset + 2]

v.put(timer, 18)
next_front = write_frame(green)
assert next_front != front and word(0x24) << 2 == front
assert bytes(c.mem_read(front, 40960)) == composed, "pending write changed DMA-owned memory"
assert scene_stats()[2] == 0
complete(31)
assert word(0x24) << 2 == next_front and scene_stats()[2] == 1
assert timing()[2:4] == (baseline[2] + 2, baseline[3] + 1)
assert timing()[-1] == 21  # Time to observe the hardware latch, not panel Hz.
complete(52)
assert scene_stats()[2] == 2 and scene_stats()[4] == 21

# A hidden base change must survive an overlay-only repaint/removal
# without submitting another scene.
hidden = bytearray(green)
hidden[offset:offset + 2] = b"\xff\xff"
before_clean = len(cleaned)
write_frame(bytes(hidden))
assert len(cleaned) == before_clean and scene_stats()[2] == 2
assert draw_overlay(packet()) == 16
v.call("refresh")
assert word(0x24) << 2 == next_front, "overlay-only repaint should reuse the retired front"
assert bytes(c.mem_read(next_front, 40960)) == hidden
assert v.call("display_capture", cap) == 0
assert bytes(c.mem_read(cap + logical_offset, 2)) == b"\xff\xff"
complete(73)
assert scene_stats()[2] == 2, "overlay-only transfer counted as a game frame"
v.call("overlay_close")

# Do not assign an old app's in-flight completion to a new framebuffer owner.
write_frame(red)
v.put(v.addr["fb_owner"], 901)
complete(94)
assert scene_stats()[2] == 0

# General overlay can occupy the complete configured area without taking
# the game's framebuffer. Memory belongs to LCDC until completion even
# if another overlay packet supersedes the currently submitted one.
def rgb(x, y):
    assert v.call("display_capture", cap) == 0
    return bytes(c.mem_read(cap + (y * 160 + x) * 2, 2))

v.put(timer, 115)
assert rgb(102, 2) == b"\x00\xf8", "the kernel must not produce another plane"
assert v.call("overlay_open", 999) == 0
assert v.call("overlay_open", 1000) == (-16 & 0xffffffff)

front = word(0x24) << 2
base_frames = scene_stats()[2]
full = packet(0, 112, 160, 16, b"\x34\x12" + b"\x00\x1f" * 2558 + b"\x78\x56")
assert draw_overlay(full) == 5136  # 2560 pixels touching both far boundaries.
v.call("refresh")
assert word(0x24) << 2 == front, "overlay-only console/game update should reuse front"
assert rgb(0, 112) == b"\x34\x12" and rgb(159, 127) == b"\x78\x56"
assert rgb(1, 112) == b"\x00\x1f" and rgb(0, 111) == b"\x00\xf8"
assert rgb(102, 2) == b"\x00\xf8"
owned = bytes(c.mem_read(front, 40960))
small = packet(159, 0, 1, 1, b"\xcd\xab")
assert draw_overlay(small) == len(small)
# All invalid attempts preserve the valid staging packet. No input needed to
# trigger exposure; refresh sees the pending change on the next free turn.
for invalid in (small[:-1], packet(159, 0, 2, 1, b"\0"*4),
                packet(1), packet(reserved=1), packet(0, 0, 160, 17)):
    assert draw_overlay(invalid) == (-22 & 0xffffffff), invalid[:16]
assert draw_overlay(b"") == 0
v.call("refresh")
assert bytes(c.mem_read(front, 40960)) == owned
assert rgb(159, 0) == b"\x00\xf8"
complete(136)
assert word(0x24) << 2 == front and rgb(159, 0) == b"\xcd\xab"
assert rgb(0, 112) == b"\x00\xf8" and rgb(159, 127) == b"\x00\xf8"
assert scene_stats()[2] == base_frames
assert draw_overlay(packet()) == 16
complete(157)
assert rgb(159, 0) == b"\x00\xf8" and rgb(102, 2) == b"\x00\xf8"
complete(178)
assert scene_stats()[2] == base_frames

# Change backend at a retired frame, then damage the last physical pixel.
assert v.call("display_mode", 5) == 5
v.call("refresh")
v.call("refresh")
complete(180)
base_image = bytes(c.mem_read(field("previous_frame"), 40960))
changed = base_image[:-2] + bytes(b ^ 255 for b in base_image[-2:])
newptr = write_frame(changed)
assert word(0x24) << 2 == newptr + 40956
assert word(0x04) == word(0x0c) == word(0x2c) == 2 | (1 << 16)
assert word(0x30) == 128
complete(182)
# The rotated HUD has an odd physical width. Padded DMA rows must not
# change the ABI or allow a later write into the submitted plane.
badge = packet(102, 2, 56, 19, b"\x1f\x00" * (56*19))
assert draw_overlay(badge) == len(badge)
v.call("refresh")
assert word(0x50) & 1 and word(0x60) == 20
assert word(0x5c) == 20 | (56 << 16) and word(0x64) == 0
assert word(0x68) == 255 and word(0x04) == 20 | (56 << 16)
osd_addr = word(0x54) << 2
assert bytes(c.mem_read(osd_addr, 2)) == changed[(102*128+106)*2:(102*128+107)*2]
assert bytes(c.mem_read(osd_addr+42, 38)) == b"\x1f\x00" * 19
assert bytes(c.mem_read(newptr, 40960)) == changed
assert rgb(102, 2) == b"\x1f\x00"
assert draw_overlay(packet()) == 16
v.call("refresh")
assert word(0x50) & 1 and rgb(102, 2) == b"\x1f\x00"
complete(184)
assert word(0x50) == 0
complete(186)
assert v.call("display_mode", 3) == 3
v.call("refresh")
v.call("refresh")
complete(188)
assert word(0x04) == 128 | (160 << 16)
base_frames = scene_stats()[2]
commands.clear()
modes.clear()

# Lose the latch with the generic rectangle submitted; the timeout must
# restore the unpainted scene for line output and retain overlay priority.
assert draw_overlay(small) == len(small)
write_frame(green)
before = timing()
v.put(timer, 288)
v.put(lcm, 2)
v.call("refresh")
v.call("refresh")  # Reset alone must not enter a still-busy LCM.
waiting = timing()
assert waiting[2:5] == (before[2], before[3], before[4] + 1), waiting
v.put(lcm, 0)
v.call("refresh")
after = timing()
assert after[1] == 1 and after[2:5] == (before[2] + 1, before[3] + 1, before[4] + 1), after
assert not commands and not modes
assert scene_stats()[2] == base_frames + 1, "timed-out LCDC frame counted alongside fallback"
assert bytes(v.display_source) == green
assert rgb(159, 0) == b"\xcd\xab" and rgb(102, 2) == b"\xe0\x07"
v.call("overlay_close")
v.call("refresh")
assert bytes(v.display_source) == green
assert rgb(159, 0) == b"\xe0\x07" and rgb(102, 2) == b"\xe0\x07"
assert scene_stats()[2] == base_frames + 1
v.close()
print("ARM LCDC one-time RAMWR, bus-idle completion, protected buffers, generic overlay and fallback OK")
