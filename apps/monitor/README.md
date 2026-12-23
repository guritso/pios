# Monitor 1.0

Read-only graphical system monitor for the local display or Desktop window. It uses `SYS_CPU`, `SYS_RAM`, `SYS_SWAP`, `SYS_PROCSTAT`, and `SYS_DISKS`, the same counters used by existing PiOS shell commands. CPU is the kernel's process CPU window, not display FPS. CPU measurements are unavailable on the ARM emulator; `--` is shown when a sample is unavailable. RAM reflects kernel-accounted RAM, not a hardcoded nominal size. Swap rows appear only for active detected backing stores. Dedicated VRAM is not reported because the existing generic ABI exposes no separate VRAM counter.

- Overview: CPU, RAM used/total/free, active swap and process count.
- Tasks: real PID, process name, CPU sample and resident KiB, sorted by measured CPU and refreshed every second. New/untimed processes use `--`. The sample cache grows in anonymous OS pages, reuses stale PID records, and releases pages when the app exits. There is no fixed process count. If actual page allocation fails, the app streams every PID in PID order, shows a PID-order footer, and uses `--` where sampling was unavailable instead of truncating the process list.
- Storage: real human-readable filesystem usage, including asynchronous SD counting when needed. Disk queries are only issued on the Storage tab.

Left/Right (4/6) change tab, Menu advances tab, Up/Down (2/8) scroll tasks, Green refreshes, Back exits. The Desktop's short Red closes the focused application. No files or processes are modified. Theme defaults to the Desktop appearance file when present and accepts `--light` or `--dark`. CPU samples use the real terminal accounting, so a simultaneous CPU reader on the same TTY may shorten the aggregate window.

```
pkg -S monitor
DISPLAY=:0 monitor
DISPLAY=:0 monitor --light
```

Test with `make -C apps/monitor check`. The test uses a disposable signed FAT16 package registry and real ARM devices; no physical card is changed. Generated PNGs are stored in `build/monitor-*.png`.
