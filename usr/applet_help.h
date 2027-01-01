#pragma once
enum applet {
#define APP(name) APP_##name,
#include "pios/applets.def"
#undef APP
    APP_COUNT
};
static const char *const names[] = {
#define APP(name) #name,
#include "pios/applets.def"
#undef APP
};

/* Keep individual lines within the 26-column hardware terminal. */
static const char *const usage[APP_COUNT] = {
#ifdef PIOS_PAN
    [APP_service] = "service --status-all\nservice --reload\nservice NAME status|start|stop|restart|enable|disable\nBuilt-in changes require local tty.",
    [APP_serviced] = "serviced\nBoot service supervisor.",
    [APP_sshd] = "sshd\nStart the SSH service.\nSee service --help.",
    [APP_bt] = "bt [status] | stats\n  bt radio | regs | hwregs\n  bt cm4 | resolve HOST\n  bt tcp PORT | udp PORT\n  bt scan [stop] | list\n  bt paired\n  bt fallback [on|off]\n  bt pair N | connect [N]\n  bt connect P1\n  bt forget [P1]\n  bt disconnect\n  bt on | off\n  bt pause | resume\n  bt audio [status|on|off]\nControl from local console.\nN from bt list.\nP1 from bt paired.",
#else
    [APP_bt] = "bt [status]\n  bt pause | resume\n  bt reconnect\nControl from tty1.",
#endif
    [APP_id] = "id [-u|-g]\nPrint numeric IDs.",
    [APP_setpriv] = "setpriv --reuid UID\n  --regid GID CMD [ARG...]\nDrop IDs before exec.",
    [APP_grep] = "grep [-F] TEXT [FILE]\nMatch literal text.",
    [APP_battery] = "battery [status]\nRead battery telemetry.\nSee /proc/battery.",
#ifndef PIOS_NOR_BOOT
    [APP_head] = "head [-n N] [FILE]\nPrint the first N lines.",
    [APP_tail] = "tail [-n N] [FILE]\nPrint the last N lines.",
#endif
    [APP_wc] = "wc [-l|-w|-c] [FILE]\nCount lines, words, bytes.",
    [APP_stty] = "stty [size|raw|sane]\nSet echo, icanon or isig.\nUse - to disable a flag.",
    [APP_cat] = "cat FILE [OFFSET]\nRead from a byte offset.\n\n  cat /proc/version",
    [APP_clear] = "clear\nClear this terminal.",
    [APP_cp] = "cp SOURCE DEST\nCopy to a new file.\n\n  cp /tmp/a /sd/a",
    [APP_cpu] = "cpu [OFFSET]\nShow CPU measurements.",
    [APP_date] = "date [-s DATE TIME]\nRead/set the local RTC.\nYYYY-MM-DD HH:MM:SS",
    [APP_df] = "df [-h]\nShow volume usage.\n  -h  readable sizes",
#ifdef PIOS_NOR_BOOT
    [APP_dmesg] = "dmesg [OFFSET | --all]\n  dmesg --previous\nKernel log\n--all adds /var/log/kernel.log\n\n  dmesg 5",
#elif defined(PIOS_PAN)
    [APP_dmesg] = "dmesg [OFFSET | --all]\nKernel log\n\n  dmesg 5",
#else
    [APP_dmesg] = "dmesg [OFFSET | --all]\n  dmesg -b [INDEX]\nLast BT loss, newest first\n\n  dmesg 5",
#endif
    [APP_echo] = "echo [TEXT ...]\nPrint arguments.\n\n  echo hello",
    [APP_env] = "env [NAME=VALUE ...]\n  [COMMAND ...]\nList or set variables.",
    [APP_nohup] = "nohup COMMAND [ARG ...]\nIgnore hangup. Append\nterminal output to\nnohup.out.",
    [APP_file] = "file [-b] [--] FILE\nIdentify file contents.\n  -b, --brief  type only\n\n  file /bin/sh",
    [APP_free] = "free\nShow memory usage.",
    [APP_get] = "get NAME\nFetch via the gateway.\n\n  get example",
    [APP_sim] = "sim status\nProbe SIM slot 1 read-only.",
    [APP_gsm] = "gsm status\nQuery the host modem.",
    [APP_jobs] = "jobs\nShow copy progress.",
    [APP_audio] = "audio [status] | volume [0..100] | mute [on|off]\nSystem playback settings.",
    [APP_vibrate] = "vibrate [status|off|enable|disable|MILLISECONDS]\nPulse for 1..1000 ms or control vibration policy.",
    [APP_light] = "light [status|LEVEL]\nRead or set display brightness.\nlight keys [status]\nlight keys on|off|0..6\nSet keypad light.",
    [APP_logs] = "logs [OFFSET]\n  logs -b [INDEX]\nLast BT loss, newest first\n\n  logs 5",
    [APP_ls] = "ls [DIR [OFFSET]]\n  ls --all [DIR]\nList directory entries.\n\n  ls /bin 10",
    [APP_display] = "display [MODE|stats|info|awake]\ndisplay mode [MODE|default]\ndisplay rotation [0|90|180|270]\ndisplay fps [0..1000]\n0 means unlimited FPS.\nMODE without mode is live.\n  pio       changed rows\n  pio-full  full frame\n  lcdc      full frame\n  dirty     LCDC region\n  osd       region + OSD",
    [APP_lsblk] = "lsblk\nList storage devices.",
    [APP_mkdir] = "mkdir DIR\nCreate a directory.\n\n  mkdir /tmp/work",
    [APP_mount] = "mount [PATH]\n  mount /tmp sd\n  mount -a\nList or mount volumes.\n  -a, --all  use fstab",
    [APP_mv] = "mv SOURCE DEST\nMove to a new path.\n\n  mv a.txt b.txt",
    [APP_net] = "net [speedtest URL]\nShow gateway status or\nbenchmark HTTP stream.",
    [APP_ping] = "ping [HOST]\nTest the bridge or send\nICMP via host. Ctrl+C\nstops repeated probes.\n\n  ping 127.0.0.1",
    [APP_procs] = "procs [PAGE]\nList user processes.",
    [APP_ps] = "ps\nList kernel tasks.",
    [APP_pwd] = "pwd\nPrint working directory.",
    [APP_rm] = "rm FILE\nRemove one file.\n\n  rm /tmp/note",
    [APP_rmdir] = "rmdir DIR\nRemove an empty folder.\n\n  rmdir /tmp/work",
    [APP_bootctl] = "bootctl [status|list]\nbootctl rollback\nCancel trial or retire\ncurrent for verified old\nkernel. Reboot to apply.",
    [APP_reboot] = "reboot\nRestart the device.",
    [APP_shutdown] = "shutdown\nPower off the device.",
    [APP_start] = "start TASK\nStart a kernel task.\n\n  start net",
    [APP_stop] = "stop TASK\nStop a kernel task.\n\n  stop net",
    [APP_swapoff] = "swapoff [-a]\nDisable active swap.",
    [APP_swapon] = "swapon ram SIZE\n  swapon /swap SIZE\n  swapon /sd/FILE SIZE\n  swapon --show\n  swapon status\n  -a, --all  use fstab\n\n  swapon /sd/swap 8M",
    [APP_top] = "top\nMonitor CPU and memory.\nPress Ctrl+C to stop.",
    [APP_touch] = "touch FILE\nCreate or update time.\n\n  touch /tmp/note",
    [APP_tty] = "tty\nPrint terminal name.",
    [APP_umount] = "umount PATH\nUnmount a volume.\n\n  umount /sd",
    [APP_uname] = "uname\nPrint kernel version.",
    [APP_uptime] = "uptime\nShow time since boot.",
    [APP_write] = "write FILE TEXT ...\nReplace file contents.\n\n  write /tmp/note hello",
};
