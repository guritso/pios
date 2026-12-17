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
        rows.append((name, rm, size, ro, kind, filesystems.get(path, "-"), path))
    return table(
        ("NAME", "RM", "SIZE", "RO", "TYPE", "FSTYPE", "MOUNTPOINTS"), rows, (1, 2, 3)
    )


def top(raw, procs, tasks, cpu):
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
    summary = stats[0] if stats else "CPU unavailable on this build"
    if summary.startswith("CPU proc "):
        _, _, proc, _, kernel = summary.split()
        summary = f"CPU   {proc:>6} processes   {kernel:>6} kernel loop"
    memory = next((line[4:] for line in lines if line.startswith("mem ")), "")
    match = re.fullmatch(r"(\w+) heap (\d+) B free (\d+) B pages (\d+)/(\d+)", memory)
    if match:
        _source, total, free, avail, pages = match.groups()
        memory = f"Heap  {total} B total   {free} B free   {avail}/{pages} pages free"
    rows = []
    for line in procs.splitlines()[1:]:
        cols = line.split(maxsplit=5)
        if len(cols) != 6:
            continue
        pid, ppid, state, tty, ticks, name = cols
        pct, time_ms, res = usage.get(pid, ("-", "-", "-"))
        rows.append((pid, ppid, tty, state, res, pct, time_ms, ticks, name))
    desc = "Processes" if len(procs) < 207 else "Processes (partial list)"
    proc_table = table(
        ("PID", "PPID", "TTY", "STATE", "KiB", "%CPU", "CPU(ms)", "TICKS", "COMMAND"),
        rows,
        (0, 1, 4, 5, 6, 7),
        True,
    )
    workers = [r.split() for r in tasks.splitlines()[1:] if len(r.split()) == 4]
    worker_table = table(("TID", "TASK", "STATE", "RUNS"), workers, (0, 3), True)
    return f"{title}\n{summary}\n{memory}\n\n{desc}\n{proc_table}\n\nKernel tasks\n{worker_table}"
