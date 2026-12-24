"""Reconstruct missing ARM926 user-abort metadata at Unicorn's INTR hook.

Unicorn 2 stops at UC_HOOK_INTR *before* its ARM exception entry writes
IFSR/DFSR/FAR. PiOS reconstructs exception entry in Python. Translation
fault recovery also needs the would-be hardware fault status/address.
Read the active guest's CP15 tables and decode only unambiguous accesses;
do not map, modify or authorize pages. Unknown or nontranslation aborts
get a nonrecoverable status, not a stale earlier translation status.
"""
from unicorn import UcError
from unicorn import arm_const as a

USER_BASE, USER_END = 0x00400000, 0x00800000
RAM_BASE, RAM_END = 0x14000000, 0x14400000
MASK = 0xffffffff
REG = [getattr(a, "UC_ARM_REG_R" + str(i)) for i in range(13)] + [
    a.UC_ARM_REG_SP, a.UC_ARM_REG_LR, a.UC_ARM_REG_PC
]


def cp15(cpu, rn, op2=0):
    return cpu.cpr_read(15, 0, rn, 0, op2, 0, False)


def in_ram(address, size):
    return RAM_BASE <= address and address + size <= RAM_END


class UserTables:
    """Only the short-descriptor, coarse/small-page PiOS user address space."""

    def __init__(self, cpu):
        self.cpu = cpu
        control = cp15(cpu, 1)
        if not control & 1 or control & 0x80 or cp15(cpu, 13) & 0xfe000000:
            raise ValueError("unsupported MMU configuration")
        self.ttbr = cp15(cpu, 2) & ~0x3fff
        if not in_ram(self.ttbr, 16384):
            raise ValueError("invalid TTBR")
        self.dacr = cp15(cpu, 3)

    def word(self, address):
        if not in_ram(address, 4):
            raise ValueError("invalid descriptor address")
        return int.from_bytes(self.cpu.mem_read(address, 4), "little")

    def pte(self, va):
        if not USER_BASE <= va < USER_END:
            return None
        entry = self.word(self.ttbr + (va >> 20) * 4)
        # Domain client, not no-access/reserved/manager. Leave permission
        # checks to the guest CPU and never confuse section faults with
        # small-page faults.
        domain = (entry >> 5) & 15
        if entry & 3 != 1 or (self.dacr >> (2 * domain)) & 3 != 1:
            return None
        table = entry & ~0x3ff
        if not in_ram(table, 1024):
            return None
        return self.word(table + ((va >> 12) & 255) * 4)

    def access(self, va, size, write=False):
        """Return ('missing', va), ('mapped', pa), or ('unknown', None).

        Restrict to naturally aligned accesses entirely in one small page.
        We cannot equate unaligned access/alignment exceptions to translation
        faults, even when an adjacent PTE happens to be absent. PiOS emits
        uniform AP bits for each 1 KiB subpage: RO or RW in user mode.
        """
        if va & (size - 1) or (va & 4095) + size > 4096:
            return "unknown", None
        pte = self.pte(va)
        if pte == 0:
            return "missing", va
        if pte is None or pte & 3 != 2 or (pte & 0xff0) not in (
                (0xff0,) if write else (0xaa0, 0xff0)):
            return "unknown", None
        pa = (pte & ~4095) + (va & 4095)
        if not in_ram(pa, size):
            return "unknown", None
        return "mapped", pa


def arm_condition(cond, cpsr):
    n, z, c, v = ((cpsr >> bit) & 1 for bit in (31, 30, 29, 28))
    return (
        z, not z, c, not c, n, not n, v, not v, c and not z, not c or z,
        n == v, n != v, not z and n == v, z or n != v, True, False
    )[cond]


def shift_imm(value, kind, amount, cpsr):
    if kind == 0:
        return (value << amount) & MASK
    if kind == 1:
        return value >> (amount or 32)
    if kind == 2:
        signed = value if value < 1 << 31 else value - (1 << 32)
        return (signed >> (amount or 32)) & MASK
    if not amount:
        return (value >> 1) | ((cpsr & (1 << 29)) << 2)
    return ((value >> amount) | (value << (32 - amount))) & MASK


def decode(cpu, tables, pc, cpsr):
    """Ordered (VA, width, write) accesses of a known ARMv4T/v5TE instruction.

    Unsupported instructions, unaligned accesses, and unpredictable
    register overlaps in writeback loads fail closed. In multiple loads,
    refuse a base in the reglist: partial execution may overwrite it.
    The supported ordinary ARM926 addressing modes use base-restored
    aborts. Never infer an address from a modified base in ambiguous cases.
    """
    thumb = bool(cpsr & 32)
    width = 2 if thumb else 4
    state, phys = tables.access(pc, width)
    if state != "mapped":
        return []
    op = int.from_bytes(cpu.mem_read(phys, width), "little")

    def reg(n):
        return cpu.reg_read(REG[n]) & MASK if n < 15 else (pc + (4 if thumb else 8)) & MASK

    def one(va, size, write):
        return [(va & MASK, size, write)]

    def multiple(start, count, write):
        if start & 3:
            return []
        return [((start + 4 * i) & MASK, 4, write) for i in range(count)]

    if thumb:
        if op & 0xf000 == 0x5000:
            kind = (op >> 9) & 7
            return one(reg((op >> 3) & 7) + reg((op >> 6) & 7),
                       (4, 2, 1, 1, 4, 2, 1, 2)[kind], kind < 3)
        if op & 0xe000 == 0x6000:
            size = 1 if op & 0x1000 else 4
            return one(reg((op >> 3) & 7) + ((op >> 6) & 31) * size,
                       size, not op & 0x800)
        if op & 0xf000 == 0x8000:
            return one(reg((op >> 3) & 7) + ((op >> 6) & 31) * 2,
                       2, not op & 0x800)
        if op & 0xf000 == 0x9000:
            return one(reg(13) + (op & 255) * 4, 4, not op & 0x800)
        if op & 0xf800 == 0x4800:
            return one(((pc + 4) & ~3) + (op & 255) * 4, 4, False)
        if op & 0xf000 == 0xc000:
            rn, regs = (op >> 8) & 7, op & 255
            if not regs or regs & (1 << rn):
                return []
            return multiple(reg(rn), regs.bit_count(), not op & 0x800)
        if op & 0xf600 == 0xb400:
            n = (op & 511).bit_count()
            push = not op & 0x800
            return multiple(reg(13) - (4 * n if push else 0), n, push)
        return []

    if not arm_condition(op >> 28, cpsr):
        return []
    rn, rd = (op >> 16) & 15, (op >> 12) & 15
    write = not op & (1 << 20)
    pre, add = bool(op & (1 << 24)), bool(op & (1 << 23))
    writeback = not pre or bool(op & (1 << 21))
    if op & 0x0c000000 == 0x04000000:
        if writeback and (rn == 15 or rn == rd):
            return []
        offset = op & 4095
        if op & (1 << 25):
            if op & 16 or op & 15 == 15:  # register specified shift or PC index
                return []
            offset = shift_imm(reg(op & 15), (op >> 5) & 3, (op >> 7) & 31, cpsr)
        return one(reg(rn) + ((offset if add else -offset) if pre else 0),
                   1 if op & (1 << 22) else 4, write)
    if op & 0x0e000090 == 0x00000090 and op & 0x60:
        kind = (op >> 5) & 3
        if (write and kind != 1) or (rd == 15) or (
                writeback and (rn == 15 or rn == rd)):
            return []  # includes double-word ARMv5TE transfers, not decoded
        if op & (1 << 22):
            offset = ((op >> 8) & 15) * 16 + (op & 15)
        else:
            if (op >> 8) & 15 or op & 15 == 15:
                return []
            offset = reg(op & 15)
        return one(reg(rn) + ((offset if add else -offset) if pre else 0),
                   1 if kind == 2 else 2, write)
    if op & 0x0e000000 == 0x08000000:
        regs = op & 0xffff
        if not regs or rn == 15 or op & (1 << 22) or regs & (1 << rn):
            return []
        n = regs.bit_count()
        start = reg(rn) - (4 * n if not add else 0) + (4 if add == pre else 0)
        return multiple(start, n, write)
    return []


def translation_address(cpu, intno, pc, cpsr):
    """Return proven first missing page translation address or None.

    For multi-access instructions examine *every preceding* access in
    architectural order; an earlier mapped-but-inaccessible, unaligned, or
    unsupported page can never be skipped to a later missing PTE.
    """
    if cpsr & 31 != 16 or intno not in (3, 4):
        return None
    try:
        tables = UserTables(cpu)
        if intno == 3:
            return pc if tables.access(pc, 2 if cpsr & 32 else 4)[0] == "missing" else None
        accesses = decode(cpu, tables, pc, cpsr)
        for va, size, write in accesses:
            state, _ = tables.access(va, size, write)
            if state == "missing":
                return va
            if state != "mapped":
                break
    except (UcError, ValueError, OverflowError):
        pass
    return None
