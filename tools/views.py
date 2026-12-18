"""Terminal views of PiOS replies. Never substitute Linux host statistics."""

import re
import shutil
import sys


def table(headers, rows, numeric=(), highlight=False):
    widths = [max(map(len, col)) for col in zip(headers, *rows)]

    def fmt(row):
        return "  ".join(
            val.rjust(widths[i]) if i in numeric else val.ljust(widths[i])
            for i, val in enumerate(row)
        ).rstrip()

    head = fmt(headers)
    if highlight and sys.stdout.isatty():
        head = (
            "\033[7m"
            + head.ljust(min(120, shutil.get_terminal_size().columns - 1))
            + "\033[0m"
        )
    return "\n".join([head, *(fmt(row) for row in rows)])


def lsblk(raw, mount):
    # Logical block devices from fs/block.c. RM and RO describe PiOS policy.
    devices = {
        "ram0": ("0", "0", "ram"),
        "mmcblk0": ("1", "0", "card"),
        "nv-cow": ("0", "0", "overlay"),
        "nv-ro": ("0", "1", "nv"),
    }
    filesystems = {}
    for line in mount.splitlines():
        cols = line.split()
        if len(cols) >= 2 and cols[1].startswith("FAT"):
            filesystems[cols[0]] = cols[1]
    rows = []
    for line in raw.splitlines()[1:]:
        name, size, path = line.split()
        rm, ro, kind = devices.get(name, ("-", "-", "-"))
        if size == "-":
            ro = "-"
        rows.append((name, rm, size, ro, kind, filesystems.get(path.split(",")[0], "-"), path))
    return table(
        ("NAME", "RM", "SIZE", "RO", "TYPE", "FSTYPE", "MOUNTPOINTS"), rows, (1, 2, 3)
    )


def process_table(read):
    """Collect complete kernel rows, once per PID, across the small wire replies."""
    page = read("procs 0")
    if not page.startswith("PID "):
        old = read("procs")  # Compatibility with builds that reject the argument.
        return old, len(old) >= 207
    lines, seen, offset = [], set(), 0
    while True:
        records = page.splitlines()
        if not records or not records[0].startswith("PID "):
            return "\n".join(lines), True
        if not lines:
            lines.append(records[0])
        cursor = re.fullmatch(r"\[offset (\d+)\]", records[-1])
        for record in records[1:-1] if cursor else records[1:]:
            pid, _, _ = record.partition(" ")
            if pid.isdecimal() and pid not in seen:
                seen.add(pid)
                lines.append(record)
        if not cursor:
            # Some old applets ignore an argument and return a truncated MSG.
            # A new applet can also fill page 0 exactly: its next page is empty.
            ambiguous = not offset and len(page) >= 207
            partial = ambiguous and read(f"procs {len(seen)}").strip() != records[0]
            return "\n".join(lines), partial
        following = int(cursor[1])
        if following <= offset:
            return "\n".join(lines), True
        offset = following
        page = read(f"procs {offset}")


def _kib(size):
    if size < 1024:
        return f"{size} KiB"
    value = f"{size / 1024:.2f}".rstrip("0").rstrip(".")
    return f"{value} MiB"


def _memory_rows(lines):
    """Show swap only when the firmware reports an enabled tier."""
    rows = []
    wire = next((line.split() for line in lines if line.startswith("ram ")), None)
    sample = None
    if wire and len(wire) == 4 and all(value.isdecimal() for value in wire[1:]):
        total, used, avail = map(int, wire[1:])
        if total and used + avail == total:
            sample = total, used, avail
    if not wire:
        mem = next((line[4:] for line in lines if line.startswith("mem ")), "")
        match = re.fullmatch(r"\w+ heap (\d+) B free (\d+) B pages (\d+)/(\d+)", mem)
        if match:
            heap, free, avail, pages = map(int, match.groups())
            if free <= heap and avail <= pages:
                total = heap // 1024 + pages * 4
                avail = free // 1024 + avail * 4
                sample = total, total - avail, avail
    if sample:
        total, used, avail = sample
        rows.append(f"RAM     {_kib(total)} managed, {_kib(used)} used, {_kib(avail)} avail")
    else:
        rows.append("RAM     unavailable")
    # KiB: logical data in compressed RAM, its physical cost and budget,
    # then occupied and provisioned microSD space. Never add RAM to swap.
    for line in lines:
        fields = line.split()
        if len(fields) != 6 or fields[0] != "swap" or not all(s.isdecimal() for s in fields[1:]):
            continue
        logical, occupied, budget, sd_used, sd_total = map(int, fields[1:])
        if occupied > budget or sd_used > sd_total or (logical and not budget):
            continue
        if budget:
            rows.append(f"VRAM    {_kib(occupied)} / {_kib(budget)} used")
        if sd_total:
            rows.append(f"Swap SD {_kib(sd_used)} / {_kib(sd_total)} used")
        break
    return rows


def cpu_counters(read):
    """Return per-PID (clock, CPU time, KiB), or None on legacy firmware."""
    rows, offset = {}, 0
    while True:
        lines = read(f"cpu {offset}").splitlines()
        stamp = re.fullmatch(r"CPU ticks (\d+)", lines[0]) if lines else None
        if not stamp:
            return None
        clock = int(stamp[1])
        cursor = re.fullmatch(r"\[offset (\d+)\]", lines[-1])
        for line in (lines[1:-1] if cursor else lines[1:]):
            row = line.split()
            if len(row) == 3 and all(col.isdecimal() for col in row):
                rows.setdefault(row[0], (clock, *map(int, row[1:])))
        if not cursor:
            return rows
        following = int(cursor[1])
        if following <= offset:
            return None
        offset = following


def counter_usage(previous, current):
    result = {}
    for pid, (clock, ms, kib) in current.items():
        prior = previous.get(pid)
        percent = "-"
        if prior:
            elapsed = (clock - prior[0]) & 0xffffffff
            delta = (ms - prior[1]) & 0xffffffff
            if 100 <= elapsed <= 10000 and delta <= elapsed:
                percent = f"{100 * delta / elapsed:.1f}"
        result[pid] = (percent, str(ms), str(kib))
    return result


def cpu_order(row):
    try:
        value = float(row[5].removesuffix("%"))
    except ValueError:
        value = -1
    if not 0 <= value <= 100:
        value = -1
    return -value, int(row[0]) if row[0].isdecimal() else float("inf")


def top(raw, procs, tasks, cpu, *, partial=None, counters=None):
    lines = raw.splitlines()
    ms = int(lines[0].split()[1])
    days, seconds = divmod(ms // 1000, 86400)
    minutes, sec = divmod(seconds, 60)
    hours, minute = divmod(minutes, 60)
    elapsed = (f"{days}d " if days else "") + f"{hours:02}:{minute:02}:{sec:02}"
    title = f"top - up {elapsed}"
    stats = cpu.splitlines()
    usage = {}
    for line in stats[2:]:
        parts = line.split()
        if len(parts) == 4:
            usage[parts[0]] = parts[1:]
    if counters is not None:
        usage = counters
    summary = stats[0] if stats else "CPU unavailable on this build"
    if summary.startswith("CPU proc "):
        _, _, proc, _, kernel = summary.split()
        summary = f"CPU     {proc} processes   {kernel:>6} kernel loop"
    elif summary == "CPU sampling":
        summary = "CPU     sampling"
    rows = []
    for line in procs.splitlines()[1:]:
        cols = line.split(maxsplit=5)
        if len(cols) != 6:
            continue
        pid, ppid, state, tty, ticks, name = cols
        pct, time_ms, res = usage.get(pid, ("-", "-", "-"))
        rows.append((pid, ppid, tty, state, res, pct, time_ms, ticks, name))
    rows.sort(key=cpu_order)
    if partial is None:
        partial = len(procs) >= 207
    desc = "Processes (partial list)" if partial else "Processes"
    proc_table = table(
        ("PID", "PPID", "TTY", "STATE", "KiB", "%CPU", "CPU(ms)", "TICKS", "COMMAND"),
        rows,
        (0, 1, 4, 5, 6, 7),
        True,
    )
    workers = [r.split() for r in tasks.splitlines()[1:] if len(r.split()) == 4]
    worker_table = table(("TID", "TASK", "STATE", "RUNS"), workers, (0, 3), True)
    return "\n".join([title, summary, *_memory_rows(lines), "", desc, proc_table,
                      "", "Kernel tasks", worker_table])
