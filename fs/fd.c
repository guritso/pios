#include "pios/memory.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define PIOS_DISPLAY_DRIVER
#include "pios/display.h"
#include "pios.h"
#define PIOS_INPUT_DRIVER
#include "pios/input.h"
#include "drivers/video/windows.h"
#define PIOS_OVERLAY_DRIVER
#include "pios/overlay.h"
#include "pios/bin.h"
#include "pios/battery.h"
#include "pios/charger.h"
#include "pios/console_actions.h"
#include "pios/fd.h"
#include "pios/proc.h"
#include "pios/storage.h"
#include "pios/service.h"
#include "drivers/mmc/sd_ro.h"
#include "pios/swap.h"
#ifdef PIOS_PAN
#define PIOS_AUDIO_DRIVER
#include "pios/audio.h"
#include "pios/mic.h"
#define PIOS_VIDEO_DRIVER
#include "pios/video.h"
#include "drivers/media/radio.h"
#endif

int vfs_lookup(const char *base, const char *in, char *rooted, char *native);

struct kfile {
    uint8_t used;
    uint8_t flags;
    unsigned refs;
    struct pios_stat stat;
    uint32_t beyond; /* Logical offset past EOF, shared by dup/fork. */
    char *log_path; /* Only managed supervisor stdout/stderr; shared by dup/fork. */
    uint8_t log_closed;
    FIL fil;
};

enum { KDIR_FAT = 0, KDIR_ROOT = 1, KDIR_PROC = 2, KDIR_BIN = 3, KDIR_DEV, KDIR_PID };

struct kdir {
    uint8_t used;
    unsigned refs;
    uint8_t kind;
    uint8_t card_root;
    uint16_t pos;
    struct pios_stat stat;
    DIR dir;
};

struct kvirt {
    uint8_t used;
    unsigned refs;
    uint8_t kind;
    uint32_t off;
    struct bin_image *app;
    char *snapshot;
    unsigned snapshot_len;
    struct pios_stat stat;
};

/* Cooperative console producer and FD_OPEN consumer. The retained verbs
 * are bounded, with modulo-2^32 sequence numbers for gap detection.
 * Only a new open observes new gestures; duplicated descriptors share
 * one immutable snapshot and position as for any file description. */
enum { CONSOLE_EVENTS = 16, CONSOLE_SNAPSHOT_CAP = 512 };
static const char *const console_verbs[] = {
    NULL, "play-pause", "previous", "next", "volume-up", "volume-down"
};
static uint8_t console_events[CONSOLE_EVENTS];
static uint32_t console_head;
static unsigned console_count;

__attribute__((used, noinline)) void console_action_emit(enum console_action action)
{
    if ((unsigned)action >= sizeof console_verbs / sizeof *console_verbs || !console_verbs[action])
        return;
    console_events[console_head % CONSOLE_EVENTS] = (uint8_t)action;
    ++console_head;
    if (console_count < CONSOLE_EVENTS) ++console_count;
}

static unsigned console_snapshot(char *out)
{
    unsigned used = (unsigned)sprintf(out, "v1 %u\n", (unsigned)console_head);
    uint32_t seq = console_head - console_count;
    for (unsigned i = 0; i < console_count; ++i, ++seq) {
        const char *verb = console_verbs[console_events[seq % CONSOLE_EVENTS]];
        /* Each line needs at most 10 + 1 + 11 + 1 bytes. */
        used += (unsigned)sprintf(out + used, "%u %s\n", (unsigned)(seq + 1), verb);
    }
    return used;
}

struct kpipe {
    uint8_t used;
    unsigned readers;
    unsigned writers;
    uint8_t *buf;
    unsigned head;
    unsigned tail;
    unsigned count;
};

static struct kfile kfiles[MAX_OPEN_FILES];
static struct kdir kdirs[MAX_OPEN_FILES];
static struct kvirt kvirts[MAX_OPEN_FILES];
static struct kpipe pipes[MAX_PIPES];

int fd_volume_busy(unsigned drive)
{
    for (unsigned i=0;i<MAX_OPEN_FILES;++i) {
        if (kfiles[i].used && ((kfiles[i].log_path && drive==1) ||
            (kfiles[i].fil.obj.fs && kfiles[i].fil.obj.fs->pdrv == drive)))
            return 1;
        if (kdirs[i].used && kdirs[i].kind == KDIR_FAT &&
            kdirs[i].dir.obj.fs && kdirs[i].dir.obj.fs->pdrv == drive)
            return 1;
    }
    return 0;
}

static int map_fr(FRESULT rc)
{
    return fs_errno(rc);
}

#include "service_log.inc"

static void log_device(const struct proc *p, unsigned type, const char *event)
{
    char detail[40];
    snprintf(detail, sizeof detail, "pid=%d tty=%d", p->pid, p->tty);
    klog(type == FD_FB ? "fb0" : type == FD_INPUT ? "input0" : "overlay0", event, detail);
}

static int fd_exclusive(unsigned type)
{
    return type == FD_FB || type == FD_INPUT || type == FD_OVERLAY || type == FD_PTM ||
           type == FD_WM || type == FD_WFB || type == FD_WINPUT || type == FD_WLOST || type == FD_UINPUT || type == FD_AUDIO || type == FD_AUDIOIN || type == FD_RADIO || type == FD_VIDEO;
}

static int alloc_fd(struct proc *p)
{
    for (int i = 0; i < MAX_FDS; ++i)
        if (p->fds[i].type == FD_NONE)
            return i;
    return -EMFILE_;
}

static void free_fd_slot(struct proc *p, int fd)
{
    if (fd >= 0 && fd < MAX_FDS)
        memset(&p->fds[fd], 0, sizeof p->fds[fd]);
}

static int fd_readable(const struct pfd *ent)
{
    int acc = ent->flags & O_ACCMODE;
    return acc == O_RDONLY || acc == O_RDWR;
}

static int fd_writable(const struct pfd *ent)
{
    int acc = ent->flags & O_ACCMODE;
    return acc == O_WRONLY || acc == O_RDWR;
}

void fd_stdio(struct proc *p, int tty)
{
    memset(p->fds, 0, sizeof p->fds);
    p->tty = tty;
    p->fds[0].type = FD_CONSOLE;
    p->fds[0].flags = O_RDONLY;
    p->fds[1].type = FD_CONSOLE;
    p->fds[1].flags = O_WRONLY;
    p->fds[2].type = FD_CONSOLE;
    p->fds[2].flags = O_WRONLY;
}

static void fd_ref(const struct pfd *e)
{
    if (e->type == FD_FAT) {
        kfiles[e->index].refs++;
    } else if (e->type == FD_DIR) {
        kdirs[e->index].refs++;
    } else if (e->type == FD_VIRTUAL) {
        kvirts[e->index].refs++;
    } else if (e->type == FD_PIPE) {
        if ((e->flags & 3) == O_RDONLY)
            pipes[e->index].readers++;
        else
            pipes[e->index].writers++;
    }
}

/* Negative destination saves a private copy for shell restoration. */
int fd_dup(struct proc *p, int src, int dst)
{
    if ((unsigned)src >= MAX_FDS || !p->fds[src].type || dst >= MAX_FDS)
        return -EBADF_;
    if (src == dst) return dst;
    struct pfd copy = p->fds[src];
    if (fd_exclusive(copy.type)) return -EINVAL_;
    copy.flags &= ~FD_CLOEXEC;
    if (dst < 0) {
        dst = alloc_fd(p);
        if (dst < 0) return dst;
        copy.flags |= FD_CLOEXEC;
    } else if (p->fds[dst].type) fd_close(p, dst);
    fd_ref(&copy);
    p->fds[dst] = copy;
    return dst;
}

int fd_fcntl(struct proc *p, int fd, unsigned op, unsigned arg)
{
    if ((unsigned)fd >= MAX_FDS || !p->fds[fd].type) return -EBADF_;
    struct pfd *e = &p->fds[fd];
    switch (op) {
    case PIOS_F_DUPFD: case PIOS_F_DUPFD_CLOEXEC:
        if (arg >= MAX_FDS || fd_exclusive(e->type)) return -EINVAL_;
        for (unsigned i=arg;i<MAX_FDS;i++) if (!p->fds[i].type) {
            p->fds[i]=*e; p->fds[i].flags &= ~FD_CLOEXEC;
            if (op==PIOS_F_DUPFD_CLOEXEC) p->fds[i].flags |= FD_CLOEXEC;
            fd_ref(e); return (int)i;
        }
        return -EMFILE_;
    case PIOS_F_GETFD: return (e->flags & FD_CLOEXEC) ? PIOS_FD_CLOEXEC : 0;
    case PIOS_F_SETFD:
        if (arg & ~PIOS_FD_CLOEXEC) return -EINVAL_;
        /* Capture permission must be explicitly reopened by the next
           executable; a microphone/radio/camera descriptor cannot survive exec. */
        if((e->type==FD_AUDIOIN || e->type==FD_RADIO || e->type==FD_VIDEO) && !(arg&PIOS_FD_CLOEXEC))return -EACCES_;
        e->flags=(e->flags & ~FD_CLOEXEC) | (arg ? FD_CLOEXEC : 0);
        return 0;
    case PIOS_F_GETFL:
        return (e->flags & O_ACCMODE) |
            (e->type==FD_FAT ? kfiles[e->index].flags & O_APPEND : 0);
    case PIOS_F_SETFL:
        /* Only O_APPEND is currently mutable. Do not pretend to support
         * O_NONBLOCK or other shared flags not represented in the ABI. */
        if (arg & ~(O_ACCMODE|O_APPEND)) return -EINVAL_;
        if (e->type!=FD_FAT) return (arg & O_APPEND) ? -EINVAL_ : 0;
        if(kfiles[e->index].log_path && !(arg&O_APPEND))return -EPERM_;
        kfiles[e->index].flags=(kfiles[e->index].flags & ~O_APPEND) | (arg & O_APPEND);
        return 0;
    default: return -EINVAL_;
    }
}

static int fd_inherit_check(const struct proc *src, int fork)
{
    for (int i = 0; i < MAX_FDS; ++i) {
        const struct pfd *e = &src->fds[i];
        if (fork && fd_exclusive(e->type)) return -EBUSY_;
        if (e->type == FD_FAT && (e->index >= MAX_OPEN_FILES || !kfiles[e->index].used))
            return -EBADF_;
        if (e->type == FD_DIR && (e->index >= MAX_OPEN_FILES || !kdirs[e->index].used))
            return -EBADF_;
        if (e->type == FD_VIRTUAL && (e->index >= MAX_OPEN_FILES || !kvirts[e->index].used))
            return -EBADF_;
        if (e->type == FD_PIPE && (e->index >= MAX_PIPES || !pipes[e->index].used))
            return -EBADF_;
    }
    return 0;
}

int fd_inherit(struct proc *dst, const struct proc *src)
{
    int rc = fd_inherit_check(src, 0);
    if (rc < 0) return rc;
    memcpy(dst->fds, src->fds, sizeof dst->fds);
    for (int i = 0; i < MAX_FDS; ++i) {
        struct pfd *e = &dst->fds[i];
        if (fd_exclusive(e->type) || (e->flags & FD_CLOEXEC))
            free_fd_slot(dst, i);
        else fd_ref(e);
    }
    return 0;
}

/* Unlike spawn/exec, fork keeps FD_CLOEXEC until a later exec. Ordinary
 * open-file descriptions are shared, including file offsets and pipe ends.
 * Exclusive devices have process-specific owners: fail transactionally
 * instead of silently losing such a descriptor or duplicating ownership. */
int fd_fork(struct proc *dst, const struct proc *src)
{
    int rc = fd_inherit_check(src, 1);
    if (rc < 0) return rc;
    memcpy(dst->fds, src->fds, sizeof dst->fds);
    for (int i = 0; i < MAX_FDS; ++i) fd_ref(&dst->fds[i]);
    return 0;
}

void fd_close_all(struct proc *p)
{
    for (int i = 0; i < MAX_FDS; ++i)
        if (p->fds[i].type != FD_NONE)
            fd_close(p, i);
}

void pipe_end_close(struct pfd *e)
{
    if (e->type != FD_PIPE) return;
    unsigned idx = e->index;
    if (idx < MAX_PIPES && pipes[idx].used) {
        struct kpipe *pipe = &pipes[idx];
        if ((e->flags & 3) == O_RDONLY) {
            if (pipe->readers)
                pipe->readers--;
        } else {
            if (pipe->writers)
                pipe->writers--;
        }
        if (!pipe->readers && !pipe->writers) {
            if (pipe->buf)
                page_free((uintptr_t)pipe->buf);
            memset(pipe, 0, sizeof *pipe);
        }
    }
    memset(e, 0, sizeof *e);
}

long pipe_end_read(struct pfd *e, void *buf, uint32_t len)
{
    if (e->type != FD_PIPE || !fd_readable(e)) return -EBADF_;
    if (e->index >= MAX_PIPES || !pipes[e->index].used)
        return -EBADF_;
    struct kpipe *pipe = &pipes[e->index];
    if (!pipe->count) {
        if (!pipe->writers)
            return 0;
        return -EAGAIN_;
    }
    uint32_t n = len < pipe->count ? len : pipe->count;
    uint8_t *dst = (uint8_t *)buf;
    for (uint32_t i = 0; i < n; ++i) {
        dst[i] = pipe->buf[pipe->head];
        pipe->head = (pipe->head + 1) % PIPE_CAPACITY;
    }
    pipe->count -= n;
    return (long)n;
}

long pipe_end_write(struct pfd *e, const void *buf, uint32_t len)
{
    if (e->type != FD_PIPE || !fd_writable(e)) return -EBADF_;
    if (e->index >= MAX_PIPES || !pipes[e->index].used)
        return -EBADF_;
    struct kpipe *pipe = &pipes[e->index];
    if (!pipe->readers)
        return -EPIPE_;
    if (!len)
        return 0;
    unsigned free = PIPE_CAPACITY - pipe->count;
    if (!free || (len <= PIPE_CAPACITY && free < len))
        return -EAGAIN_;
    uint32_t n = len < free ? len : free;
    const uint8_t *src = (const uint8_t *)buf;
    for (uint32_t i = 0; i < n; ++i) {
        pipe->buf[pipe->tail] = src[i];
        pipe->tail = (pipe->tail + 1) % PIPE_CAPACITY;
    }
    pipe->count += n;
    return (long)n;
}

int fd_close(struct proc *p, int fd)
{
    if (!p || fd < 0 || fd >= MAX_FDS || p->fds[fd].type == FD_NONE)
        return -EBADF_;
    int rc = 0;
    struct pfd *e = &p->fds[fd];
    if (e->type == FD_PTM) {
        ptm_close(p, fd);
    } else if (e->type == FD_WM) {
        wm_release(p->pid);
    } else if (e->type == FD_WFB || e->type == FD_WINPUT) {
        wm_close_client(p->pid,e->type);
    } else if (e->type == FD_UINPUT) {
        /* Stateless capability: a tap cannot leave a key held. */
    } else if (e->type == FD_WLOST) {
        /* The display server already revoked and released this session. */
#ifdef PIOS_PAN
    } else if (e->type == FD_VIDEO) {
        video_close(p->pid);
    } else if (e->type == FD_RADIO) {
        radio_close(p->pid);
    } else if (e->type == FD_AUDIOIN) {
        mic_close(p->pid);
    } else if (e->type == FD_AUDIO) {
        audio_close();
#endif
    } else if (fd_exclusive(e->type)) {
        if (e->type != FD_OVERLAY || fd_writable(e)) {
            log_device(p, e->type, "close");
            if (e->type == FD_FB || e->type == FD_INPUT) wm_release(p->pid);
            if (e->type == FD_FB) fb_close();
            else if (e->type == FD_INPUT) input_close();
            else overlay_close();
        }
    } else if (e->type == FD_FAT) {
        unsigned idx = e->index;
        if (idx < MAX_OPEN_FILES && kfiles[idx].used) {
            if (kfiles[idx].refs)
                kfiles[idx].refs--;
            if (!kfiles[idx].refs) {
                if(!kfiles[idx].log_closed){
                    FRESULT fr=f_close(&kfiles[idx].fil);
                    if(fr && kfiles[idx].log_path)(void)f_abandon(&kfiles[idx].fil);
                    rc=map_fr(fr);
                }
                free(kfiles[idx].log_path);
                memset(&kfiles[idx], 0, sizeof kfiles[idx]);
            }
        }
    } else if (e->type == FD_DIR) {
        unsigned idx = e->index;
        if (idx < MAX_OPEN_FILES && kdirs[idx].used) {
            if (kdirs[idx].refs)
                kdirs[idx].refs--;
            if (!kdirs[idx].refs) {
                if (kdirs[idx].kind == KDIR_FAT)
                    f_closedir(&kdirs[idx].dir);
                memset(&kdirs[idx], 0, sizeof kdirs[idx]);
            }
        }
    } else if (e->type == FD_VIRTUAL) {
        unsigned idx = e->index;
        if (idx < MAX_OPEN_FILES && kvirts[idx].used) {
            if (kvirts[idx].refs)
                kvirts[idx].refs--;
            if (!kvirts[idx].refs) {
                bin_release(kvirts[idx].app);
                free(kvirts[idx].snapshot);
                memset(&kvirts[idx], 0, sizeof kvirts[idx]);
            }
        }
    } else if (e->type == FD_PIPE) {
        pipe_end_close(e);
    }
    memset(e, 0, sizeof *e);
    return rc;
}

static int virtual_kind(const char *rooted)
{
    if (!strcmp(rooted, "/proc/version"))
        return INFO_VERSION;
    if (!strcmp(rooted, "/proc/uptime"))
        return INFO_UPTIME;
    if (!strcmp(rooted, "/proc/sdio")) return INFO_SDIO;
    if (!strcmp(rooted, "/proc/memstat")) return INFO_MEMSTAT;
    if (!strcmp(rooted, "/proc/meminfo"))
        return INFO_MEMINFO;
    if (!strcmp(rooted, "/proc/tasks"))
        return INFO_TASKS;
    if (!strcmp(rooted, "/proc/net"))
        return INFO_NET;
    if (!strcmp(rooted, "/proc/kmsg"))
        return INFO_KMSG;
    if (!strcmp(rooted, "/proc/console-actions"))
        return INFO_CONSOLE_ACTIONS;
    if (!strcmp(rooted, "/proc/charger")) return INFO_CHARGER;
    if (!strcmp(rooted, "/proc/battery"))
        return INFO_BATTERY;
#ifdef PIOS_PAN
    if (!strcmp(rooted, "/proc/audio"))
        return INFO_AUDIO;
#endif
    return 0;
}

static int proc_namespace(const char *rooted)
{
    return !strncmp(rooted, "/proc", 5) && (!rooted[5] || rooted[5] == '/');
}

static int mount_root_path(const char *rooted)
{
    return !strcmp(rooted, "/tmp") || !strcmp(rooted, "/sd") ||
           !strcmp(rooted, "/internal") || !strcmp(rooted, "/stock") || !strcmp(rooted, "/run");
}

static int stock_rooted(const char *rooted)
{
    return !strcmp(rooted, "/stock") || !strncmp(rooted, "/stock/", 7);
}

/* FAT's long-filename stat object belongs only to writable FAT paths.
   Inlining it into fd_open also charges its frame to every /dev and /proc
   open, where that storage has no purpose. */
static __attribute__((noinline)) int fat_is_directory(const char *native)
{
    FILINFO st;
    return !f_stat(native, &st) && (st.fattrib & AM_DIR);
}

/* FAT lacks Unix ownership, mode and inode metadata. These capability
 * bits represent actual PiOS policy: ordinary readable files may be
 * passed to the ELF/script loader, permissions are not stored on disk. */
static unsigned fat_mode(const char *rooted, unsigned attr)
{
    unsigned mode=(attr & AM_DIR)?PIOS_S_IFDIR:PIOS_S_IFREG;
    mode |= 0555;
    if (!(attr & AM_RDO) && !stock_rooted(rooted) && !vfs_tmp_protected(rooted))
        mode |= 0222;
    return mode & (PIOS_S_IFMT | fat_permissions(rooted));
}
static void fat_stat_info(const char *rooted,const FILINFO *info,struct pios_stat *out)
{
    out->mode=fat_mode(rooted,info->fattrib);
    out->size=info->fsize;
    out->date=info->fdate;
    out->time=info->ftime;
    out->dev=info->volume+1;
    out->ino=info->entry_id;
}

int fd_stat(struct proc *p,const char *path,struct pios_stat *out)
{
    if (!p || !path || !*path) return -EINVAL_;
    memset(out,0,sizeof *out);
    const char *base = p->cwd[0]?p->cwd:"/tmp";
    char rooted[PATH_CAP],native[PATH_CAP];
    if (!vfs_canon(base,path,rooted)) return -EINVAL_;
    if (!path_allowed(p, rooted, 0)) return -EACCES_;
    if (!strcmp(rooted,"/") || !strcmp(rooted,"/proc") ||
        !strcmp(rooted,"/bin") || !strcmp(rooted,"/dev")) {
        out->mode=PIOS_S_IFDIR|0555;
        out->dev=101;out->ino=!strcmp(rooted,"/")?1:!strcmp(rooted,"/proc")?2:!strcmp(rooted,"/bin")?3:4;
        return 0;
    }
    if (!strcmp(rooted,"/dev/tty")) {
        if (!tty_device_access(p)) return -ENODEV_;
        out->mode=PIOS_S_IFCHR|0666;out->dev=106;out->ino=(uint32_t)p->tty;return 0;
    }
    if (!strcmp(rooted,"/dev/null")) {out->mode=PIOS_S_IFCHR|0666;out->dev=102;out->ino=1;return 0;}
    if (!strcmp(rooted,UINPUT_DEVICE)) {
        out->mode=PIOS_S_IFCHR|(tty_device_access(p)?0200:0);
        out->dev=102;out->ino=9;return 0;
    }
#ifdef PIOS_PAN
    if (!strcmp(rooted,VIDEO_DEVICE)) {
        out->mode=PIOS_S_IFCHR|(tty_local_control(p)?0444:0);
        out->dev=102;out->ino=13;return 0;
    }
    if (!strcmp(rooted,RADIO_DEVICE)) {
        out->mode=PIOS_S_IFCHR|(tty_local_control(p)?0444:0);
        out->dev=102;out->ino=12;return 0;
    }
    if (!strcmp(rooted,MIC_DEVICE)) {
        out->mode=PIOS_S_IFCHR|(tty_local_control(p)?0444:0);
        out->dev=102;out->ino=11;return 0;
    }
    if (!strcmp(rooted,AUDIO_DEVICE)) {
        out->mode=PIOS_S_IFCHR|(tty_device_access(p)?0200:0);
        out->dev=102;out->ino=10;return 0;
    }
#endif
    if (!strcmp(rooted,WM_DEVICE)||!strcmp(rooted,"/dev/ptmx")||
        !strcmp(rooted,"/dev/fb0")||!strcmp(rooted,"/dev/input0")||
        !strcmp(rooted,"/dev/overlay0")) {
        out->mode=PIOS_S_IFCHR;out->dev=102;
        out->ino=!strcmp(rooted,WM_DEVICE)?2:!strcmp(rooted,"/dev/ptmx")?3:
            !strcmp(rooted,"/dev/fb0")?4:!strcmp(rooted,"/dev/input0")?5:
            8;
        if (tty_device_access(p)||!strcmp(rooted,"/dev/ptmx"))
            out->mode |= !strcmp(rooted,WM_DEVICE)||!strcmp(rooted,"/dev/ptmx")||
                !strcmp(rooted,"/dev/overlay0") ? 0666 :
                !strcmp(rooted,"/dev/input0")?0444:0222;
        return 0;
    }
    struct bin_image *app=bin_lookup(rooted);
    if (app) {out->mode=PIOS_S_IFREG|0555;out->size=app->size;out->dev=103;out->ino=bin_inode(rooted);return 0;}
    struct proc *target = proc_path_lookup(rooted, "");
    if (target) {
        out->mode = PIOS_S_IFDIR | 0555;
        out->dev = 107;
        out->ino = target->pid;
        return 0;
    }
    target = proc_path_lookup(rooted, "/status");
    if (target) {
        out->mode = PIOS_S_IFREG | 0444;
        out->dev = 108;
        out->ino = target->pid;
        return 0;
    }
    int kind=virtual_kind(rooted);
    if (kind) {out->mode=PIOS_S_IFREG|0444;out->dev=104;out->ino=kind;return 0;}
    if (bin_path(rooted)||proc_namespace(rooted)) return -ENOENT_;
    int rc=vfs_lookup(base,path,rooted,native);
    if (rc) return rc;
    fs_init();
    if (mount_root_path(rooted)) {
        DIR d; FRESULT fr=f_opendir(&d,native);
        if (fr) return map_fr(fr);
        out->dev=d.obj.fs->pdrv+1;f_closedir(&d);
        FILINFO info;
        if (!f_stat(native,&info))fat_stat_info(rooted,&info,out);
        else {out->mode=fat_mode(rooted,AM_DIR);out->ino=1;}
        return 0;
    }
    FILINFO info;
    FRESULT fr=f_stat(native,&info);
    if (fr) return map_fr(fr);
    fat_stat_info(rooted,&info,out);
    return 0;
}

int fd_access(struct proc *p, const char *path, unsigned mode)
{
    if (mode & ~(PIOS_R_OK|PIOS_W_OK|PIOS_X_OK)) return -EINVAL_;
    struct pios_stat st;
    int rc=fd_stat(p,path,&st);
    if (rc < 0) return rc;
    /* fd_stat already checked membership in the mapped FAT area. Owner
       and permitted group have identical rights on a shared mount. */
    return (mode & ~((st.mode >> 6) & 7)) ? -EACCES_ : 0;
}

int fd_fstat(struct proc *p,int fd,struct pios_stat *out)
{
    if ((unsigned)fd>=MAX_FDS || !p->fds[fd].type) return -EBADF_;
    struct pfd *e=&p->fds[fd];
    memset(out,0,sizeof *out);
    switch(e->type){
    case FD_FAT:
        if (e->index>=MAX_OPEN_FILES||!kfiles[e->index].used) return -EBADF_;
        *out=kfiles[e->index].stat;out->size=f_size(&kfiles[e->index].fil);return 0;
    case FD_DIR:
        if (e->index>=MAX_OPEN_FILES||!kdirs[e->index].used)return -EBADF_;
        *out=kdirs[e->index].stat;return 0;
    case FD_VIRTUAL:
        if (e->index>=MAX_OPEN_FILES||!kvirts[e->index].used)return -EBADF_;
        *out=kvirts[e->index].stat;
        out->size=kvirts[e->index].app?kvirts[e->index].app->size:kvirts[e->index].snapshot_len;
        return 0;
    case FD_PIPE:out->mode=PIOS_S_IFIFO|0666;out->dev=105;out->ino=e->index+1;return 0;
    case FD_NULL:out->mode=PIOS_S_IFCHR|0666;out->dev=102;out->ino=1;return 0;
    case FD_VIDEO:out->mode=PIOS_S_IFCHR|0444;out->dev=102;out->ino=13;return 0;
    case FD_CONSOLE:out->mode=PIOS_S_IFCHR|0666;out->dev=106;out->ino=(uint32_t)p->tty;return 0;
    default:out->mode=PIOS_S_IFCHR|(fd_readable(e)?0444:0)|(fd_writable(e)?0222:0);return 0;
    }
}

int fd_open(struct proc *p, const char *path, int flags)
{
    if (!p || !path || !*path)
        return -EINVAL_;
    int acc = flags & O_ACCMODE;
    if (acc == O_ACCMODE)
        return -EINVAL_;
    int want_read = acc == O_RDONLY || acc == O_RDWR;
    int want_write = acc == O_WRONLY || acc == O_RDWR;
    const char *base = p->cwd[0] ? p->cwd : "/tmp";
    char rooted[PATH_CAP], native[PATH_CAP];
    if (!vfs_canon(base, path, rooted))
        return -EINVAL_;

    if (!path_allowed(p, rooted, want_write || (flags & (O_CREAT | O_TRUNC)))) return -EACCES_;
    if(flags&O_PIOS_SERVICE_LOG){
#ifdef PIOS_PAN
        if(p->cred.uid || p->pid!=service_user_owner())return -EPERM_;
        if((flags&~FD_CLOEXEC)!=(O_WRONLY|O_CREAT|O_APPEND|O_PIOS_SERVICE_LOG) ||
           !log_path_valid(rooted))return -EINVAL_;
#else
        /* The legacy profile has no userspace service supervisor. */
        return -ENOSYS_;
#endif
    }
    if (!strcmp(rooted, UINPUT_DEVICE)) {
        if (flags & O_DIRECTORY) return -ENOTDIR_;
        if ((flags & ~FD_CLOEXEC) != O_WRONLY) return -EINVAL_;
        if (!tty_device_access(p)) return -EACCES_;
        int fd=alloc_fd(p);
        if(fd<0)return fd;
        p->fds[fd]=(struct pfd){FD_UINPUT,O_WRONLY|FD_CLOEXEC,0};
        return fd;
    }
    if (!strcmp(rooted, WM_DEVICE)) {
        if (flags & O_DIRECTORY) return -ENOTDIR_;
        if (flags != O_RDWR) return -EINVAL_;
        int fd=alloc_fd(p);
        if (fd<0) return fd;
        int rc=wm_acquire(p);
        if(rc<0)return rc;
        p->fds[fd]=(struct pfd){FD_WM,O_RDWR|FD_CLOEXEC,0};
        return fd;
    }
    if (!strcmp(rooted, "/dev/ptmx")) {
        if (flags & O_DIRECTORY) return -ENOTDIR_;
        if (flags != O_RDWR) return -EINVAL_;
        int fd = alloc_fd(p);
        if (fd < 0) return fd;
        int rc = ptm_open(p, fd);
        if (rc < 0) return rc;
        p->fds[fd] = (struct pfd){FD_PTM, O_RDWR | FD_CLOEXEC, 0};
        return fd;
    }
    if (!strcmp(rooted, "/dev/tty")) {
        if (flags & O_DIRECTORY) return -ENOTDIR_;
        if (!tty_device_access(p)) return -ENODEV_;
        if (flags & (O_CREAT|O_TRUNC|O_EXCL|O_APPEND)) return -EINVAL_;
        int fd=alloc_fd(p);
        if(fd<0)return fd;
        p->fds[fd]=(struct pfd){FD_CONSOLE,acc|(flags&FD_CLOEXEC),0};
        return fd;
    }
    if (!strcmp(rooted, "/dev/null")) {
        if (flags & O_DIRECTORY) return -ENOTDIR_;
        int fd = alloc_fd(p);
        if (fd < 0) return fd;
        p->fds[fd].type = FD_NULL;
        p->fds[fd].flags = acc | (flags & FD_CLOEXEC);
        return fd;
    }
#ifdef PIOS_PAN
    if (!strcmp(rooted,VIDEO_DEVICE)) {
        if(flags!=O_RDONLY && flags!=(O_RDONLY|FD_CLOEXEC))return -EINVAL_;
        if(!tty_local_control(p))return -EACCES_;
        int fd=alloc_fd(p);if(fd<0)return fd;
        int rc=video_open(p->pid);if(rc<0)return rc;
        p->fds[fd]=(struct pfd){FD_VIDEO,O_RDONLY|FD_CLOEXEC,0};
        return fd;
    }
    if (!strcmp(rooted,RADIO_DEVICE)) {
        if(flags!=O_RDONLY && flags!=(O_RDONLY|FD_CLOEXEC))return -EINVAL_;
        if(!tty_local_control(p))return -EACCES_;
        int fd=alloc_fd(p);if(fd<0)return fd;
        int rc=radio_open(p->pid);if(rc<0)return rc;
        p->fds[fd]=(struct pfd){FD_RADIO,O_RDONLY|FD_CLOEXEC,0};
        return fd;
    }
    if (!strcmp(rooted,MIC_DEVICE)) {
        if(flags!=O_RDONLY && flags!=(O_RDONLY|FD_CLOEXEC))return -EINVAL_;
        if(!tty_local_control(p))return -EACCES_;
        int fd=alloc_fd(p);if(fd<0)return fd;
        int rc=mic_open(p->pid);if(rc<0)return rc;
        p->fds[fd]=(struct pfd){FD_AUDIOIN,O_RDONLY|FD_CLOEXEC,0};
        return fd;
    }
    if (!strcmp(rooted,AUDIO_DEVICE)) {
        if(flags!=O_WRONLY)return -EINVAL_;
        if(!tty_device_access(p))return -EACCES_;
        int fd=alloc_fd(p);if(fd<0)return fd;
        int rc=audio_open(p->pid);if(rc<0)return rc;
        p->fds[fd]=(struct pfd){FD_AUDIO,O_WRONLY|FD_CLOEXEC,0};
        return fd;
    }
#endif
    unsigned type = !strcmp(rooted, "/dev/fb0") ? FD_FB :
                    !strcmp(rooted, "/dev/input0") ? FD_INPUT :
                    !strcmp(rooted, "/dev/overlay0") ? FD_OVERLAY : FD_NONE;
    if (type != FD_NONE) {
        if (flags & O_DIRECTORY) return -ENOTDIR_;
        int query = type == FD_OVERLAY && flags == O_RDONLY;
        if (!query && flags != (type == FD_INPUT ? O_RDONLY : O_WRONLY)) return -EINVAL_;
        int fd = alloc_fd(p);
        if (fd < 0) return fd;
        if (!tty_device_access(p)) return -EACCES_;
        if ((type==FD_FB || type==FD_INPUT) && wm_descendant(p)) {
            type=type==FD_FB?FD_WFB:FD_WINPUT;
            int rc=wm_open_client(p,type);
            if(rc<0)return rc;
            p->fds[fd]=(struct pfd){type,flags|FD_CLOEXEC,0};
            return fd;
        }
        if (!query) {
            int rc = type == FD_FB ? fb_open(p->pid) :
                     type == FD_INPUT ? input_open(p->pid) :
                     overlay_open(p->pid);
            if (rc) return rc;
            log_device(p, type, "open");
        }
        p->fds[fd] = (struct pfd){type, flags | (type == FD_OVERLAY ? FD_CLOEXEC : 0), 0};
        return fd;
    }
    if (flags & O_DIRECTORY) {
        if (acc != O_RDONLY || (flags & (O_CREAT | O_TRUNC | O_APPEND | O_EXCL)))
            return -EINVAL_;
        int kind = 0;
        if (!strcmp(rooted, "/"))
            kind = KDIR_ROOT;
        else if (!strcmp(rooted, "/proc"))
            kind = KDIR_PROC;
        else if (proc_path_lookup(rooted, "")) kind = KDIR_PID;
        else if (!strcmp(rooted, "/dev")) kind = KDIR_DEV;
        else if (!strcmp(rooted, "/bin")) kind = KDIR_BIN;
        else if (bin_path(rooted)) return bin_lookup(rooted) ? -ENOTDIR_ : -ENOENT_;
        else if (virtual_kind(rooted) || proc_path_lookup(rooted, "/status"))
            return -ENOTDIR_;
        else if (proc_namespace(rooted))
            return -ENOENT_;
        else {
            int rc = vfs_lookup(base, path, rooted, native);
            if (rc)
                return rc;
        }
        struct kdir *d = NULL;
        for (unsigned i = 0; i < MAX_OPEN_FILES; ++i) {
            if (!kdirs[i].used) {
                d = &kdirs[i];
                break;
            }
        }
        if (!d)
            return -ENOMEM_;
        int fd = alloc_fd(p);
        if (fd < 0)
            return fd;
        memset(d, 0, sizeof *d);
        if (kind == KDIR_FAT) {
            fs_init();
            FRESULT fr = f_opendir(&d->dir, native);
            if (fr)
                return map_fr(fr);
        }
        d->used = 1;
        d->refs = 1;
        d->kind = (uint8_t)kind;
        d->stat.mode=kind==KDIR_FAT?fat_mode(rooted,AM_DIR):PIOS_S_IFDIR|0555;
        if (kind==KDIR_FAT) {
            d->stat.dev=d->dir.obj.fs->pdrv+1;d->stat.ino=1;
            FILINFO info;
            if (!f_stat(native,&info)) fat_stat_info(rooted,&info,&d->stat);
        } else {
            if (kind == KDIR_PID) {
                d->stat.dev = 107;
                d->stat.ino = proc_path_lookup(rooted, "")->pid;
            } else {
                d->stat.dev = 101;
                d->stat.ino = kind==KDIR_ROOT?1:kind==KDIR_PROC?2:kind==KDIR_BIN?3:4;
            }
        }
        p->fds[fd].type = FD_DIR;
        p->fds[fd].flags = (uint8_t)flags;
        p->fds[fd].index = (uint16_t)(d - kdirs);
        return fd;
    }

    if (!strcmp(rooted, "/dev")) return -EISDIR_;
    if (!strcmp(rooted, "/") || !strcmp(rooted, "/proc") || !strcmp(rooted, "/bin"))
        return -EISDIR_;
    if (proc_path_lookup(rooted, "")) return -EISDIR_;
    struct proc *status_target = proc_path_lookup(rooted, "/status");
    int kind = status_target ? INFO_STATUS : virtual_kind(rooted);
    struct bin_image *app = bin_lookup(rooted);
    if (kind || app || bin_path(rooted)) {
        if (!want_read || want_write || (flags & (O_CREAT | O_TRUNC | O_APPEND | O_EXCL)) ||
            (flags & O_ACCMODE) != O_RDONLY)
            return -EROFS_;
        if (!kind && !app) return -ENOENT_;
        struct kvirt *v = NULL;
        for (unsigned i = 0; i < MAX_OPEN_FILES; ++i) {
            if (!kvirts[i].used) {
                v = &kvirts[i];
                break;
            }
        }
        if (!v)
            return -ENOMEM_;
        int fd = alloc_fd(p);
        if (fd < 0)
            return fd;
        memset(v, 0, sizeof *v);
        if (kind == INFO_SDIO || kind == INFO_MEMSTAT || kind == INFO_STATUS || kind == INFO_CONSOLE_ACTIONS || kind == INFO_BATTERY
            || kind == INFO_CHARGER
#ifdef PIOS_PAN
            || kind == INFO_AUDIO
#endif
        ) {
            /* Render directly into this open file description. A local
               max-sized array would burden every open(), including device
               opens on a 4 KiB SVC stack. Duplicated FDs share this immutable
               result; separate opens never share mutable scratch storage. */
            unsigned cap = kind == INFO_CHARGER ? CHARGER_TEXT_CAP :
                           kind == INFO_STATUS ? 192 : kind == INFO_BATTERY ? BATTERY_TEXT_CAP :
#ifdef PIOS_PAN
                           kind == INFO_AUDIO ? AUDIO_STATS_CAP :
#endif
                           CONSOLE_SNAPSHOT_CAP;
            v->snapshot = kmalloc(MEM_FS, cap);
            if (!v->snapshot)
                return -ENOMEM_;
            if (kind == INFO_SDIO) {
                const struct sd_latency *r=&sd_latency[0], *w=&sd_latency[1];
                v->snapshot_len=snprintf(v->snapshot,cap,
                    "op requests sectors multi total_ms max_ms errors\n"
                    "read %u %u %u %u %u %u\nwrite %u %u %u %u %u %u\n"
                    "swap_dma read %u write %u errors %u waits %u\n",
                    r->requests,r->sectors,r->batches,r->total_ms,r->max_ms,r->errors,
                    w->requests,w->sectors,w->batches,w->total_ms,w->max_ms,w->errors,
                    swap_dma.reads,swap_dma.writes,swap_dma.failures,swap_dma.waits);
            } else if (kind == INFO_MEMSTAT) {
                int len = memory_report(v->snapshot, cap);
                if (len < 0) {
                    free(v->snapshot);
                    v->snapshot = NULL;
                    return len;
                }
                v->snapshot_len = len;
            } else v->snapshot_len = kind == INFO_STATUS ? proc_status_snapshot(status_target, v->snapshot, cap) :
                              kind == INFO_CHARGER ? charger_snapshot(v->snapshot, cap) :
                              kind == INFO_BATTERY ? battery_snapshot(v->snapshot) :
#ifdef PIOS_PAN
                              kind == INFO_AUDIO ? audio_snapshot(v->snapshot, cap) :
#endif
                                                   console_snapshot(v->snapshot);
        }
        v->used = 1;
        v->refs = 1;
        v->kind = (uint8_t)kind;
        v->app = app;
        v->stat.mode=PIOS_S_IFREG|(app?0555:0444);
        v->stat.dev=app?103:104;
        v->stat.ino=app?bin_inode(rooted):kind;
        if (kind == INFO_STATUS) {
            v->stat.dev = 108;
            v->stat.ino = status_target->pid;
        }
        bin_hold(app);
        p->fds[fd].type = FD_VIRTUAL;
        p->fds[fd].flags = (uint8_t)flags;
        p->fds[fd].index = (uint16_t)(v - kvirts);
        return fd;
    }
    if (proc_namespace(rooted))
        return -ENOENT_;
    int rc = vfs_lookup(base, path, rooted, native);
    if (rc)
        return rc;

    if (want_write) {
        if (vfs_mutation_protected(rooted))
            return -EBUSY_;
        if (mount_root_path(rooted))
            return -EBUSY_;
        if (stock_rooted(rooted))
            return -EROFS_;
        if (copy_busy())
            return -EBUSY_;
        fs_init();
        if (fat_is_directory(native))
            return -EISDIR_;
    }
    fs_init();
    struct kfile *slot = NULL;
    for (unsigned i = 0; i < MAX_OPEN_FILES; ++i) {
        if (!kfiles[i].used) {
            slot = &kfiles[i];
            break;
        }
    }
    if (!slot)
        return -ENOMEM_;
    int fd = alloc_fd(p);
    if (fd < 0)
        return fd;
    BYTE mode = 0;
    if (want_read)
        mode |= FA_READ;
    if (want_write) {
        mode |= FA_WRITE;
        if ((flags & O_CREAT) && (flags & O_EXCL))
            mode |= FA_CREATE_NEW;
        else if ((flags & O_CREAT) && (flags & O_TRUNC))
            mode |= FA_CREATE_ALWAYS;
        else if (flags & O_CREAT)
            mode |= FA_OPEN_ALWAYS;
        else
            mode |= FA_OPEN_EXISTING;
    }
    memset(slot, 0, sizeof *slot);
    if(flags&O_PIOS_SERVICE_LOG){
        slot->log_path=kmalloc(MEM_FS,strlen(native)+1);
        if(!slot->log_path)return -ENOMEM_;
        strcpy(slot->log_path,native);
        int lr=log_open_active(slot);
        if(lr<0){free(slot->log_path);memset(slot,0,sizeof *slot);return lr;}
    }else{
        FRESULT open=f_open(&slot->fil,native,mode);
        if(open)return map_fr(open);
    }
    FRESULT fr;
    if (want_write && (flags & O_TRUNC) && !((flags & O_CREAT) && (flags & O_EXCL))) {
        fr = f_truncate(&slot->fil);
        if (fr) {
            f_close(&slot->fil);
            memset(slot, 0, sizeof *slot);
            return map_fr(fr);
        }
    }
    if (want_write && (flags & O_APPEND) && !slot->log_path) {
        fr = f_lseek(&slot->fil, f_size(&slot->fil));
        if (fr) {
            f_close(&slot->fil);
            memset(slot, 0, sizeof *slot);
            return map_fr(fr);
        }
    }
    slot->used = 1;
    slot->flags = (uint8_t)flags;
    slot->refs = 1;
    slot->stat.mode=fat_mode(rooted,0);
    FILINFO info;
    if (!f_stat(native,&info)) fat_stat_info(rooted,&info,&slot->stat);
    p->fds[fd].type = FD_FAT;
    p->fds[fd].flags = (uint8_t)flags;
    p->fds[fd].index = (uint16_t)(slot - kfiles);
    return fd;
}

/* FatFs f_lseek beyond EOF allocates undefined bytes. Explicitly fill
 * gaps with zeros, and never extend just to restore a file position. */
static uint32_t fat_offset(struct kfile *slot)
{
    return slot->beyond ? slot->beyond : (uint32_t)f_tell(&slot->fil);
}
static int fat_position(struct kfile *slot, uint32_t pos)
{
    if (pos>f_size(&slot->fil)) {
        slot->beyond=pos;
        return 0;
    }
    int rc=map_fr(f_lseek(&slot->fil,pos));
    if(!rc)slot->beyond=0;
    return rc;
}
static int fat_extend(struct kfile *slot, uint32_t size)
{
    static const unsigned char zero[512];
    FIL *f=&slot->fil;
    FRESULT fr=f_lseek(f,f_size(f));
    if(fr)return map_fr(fr);
    while(f_size(f)<size){
        unsigned n=size-(uint32_t)f_size(f);
        if(n>sizeof zero)n=sizeof zero;
        UINT done=0;
        fr=f_write(f,zero,n,&done);
        if(fr)return map_fr(fr);
        if(done!=n)return -ENOSPC_;
    }
    return 0;
}
static struct kfile *fat_fd(struct proc *p,int fd)
{
    if(!p||(unsigned)fd>=MAX_FDS||p->fds[fd].type!=FD_FAT)return NULL;
    unsigned i=p->fds[fd].index;
    return i<MAX_OPEN_FILES&&kfiles[i].used?&kfiles[i]:NULL;
}
int fd_fsync(struct proc *p,int fd)
{
    struct kfile *slot=fat_fd(p,fd);
    if(!slot)return -EBADF_;
    return slot->log_closed?-EIO_:map_fr(f_sync(&slot->fil));
}
int fd_ftruncate(struct proc *p,int fd,int32_t size)
{
    struct kfile *slot=fat_fd(p,fd);
    if(!slot||!fd_writable(&p->fds[fd]))return -EBADF_;
    if(slot->log_path)return -EPERM_;
    if(size<0)return -EINVAL_;
    uint32_t pos=fat_offset(slot);
    int rc=0;
    if((uint32_t)size<f_size(&slot->fil)){
        FRESULT fr=f_lseek(&slot->fil,(FSIZE_t)size);
        if(!fr)fr=f_truncate(&slot->fil);
        rc=map_fr(fr);
    }else if((uint32_t)size>f_size(&slot->fil)){
        rc=fat_extend(slot,(uint32_t)size);
    }
    int restored=fat_position(slot,pos);
    return rc?rc:restored;
}

long fd_read(struct proc *p, int fd, void *buf, uint32_t len)
{
    if (!p || fd < 0 || fd >= MAX_FDS || p->fds[fd].type == FD_NONE)
        return -EBADF_;
    struct pfd *e = &p->fds[fd];
    if (!fd_readable(e))
        return -EBADF_;
    if (!len)
        return 0;
    if (e->type == FD_NULL) return 0;
#ifdef PIOS_PAN
    if (e->type == FD_VIDEO)
        return tty_local_control(p)?video_read(p->pid,buf,len):-EACCES_;
    if (e->type == FD_RADIO)
        return tty_local_control(p)?radio_read(p->pid,buf,len):-EACCES_;
    if (e->type == FD_AUDIOIN)
        return tty_local_control(p)?mic_read(p->pid,buf,len):-EACCES_;
#endif
    if (e->type == FD_PTM) return ptm_read(p, fd, buf, len);
    if (e->type == FD_CONSOLE)
        return tty_console_read(p->tty, buf, len);
    if (e->type == FD_INPUT) return input_read(buf, len);
    if (e->type == FD_WINPUT) return wm_read(p->pid,buf,len);
    if (e->type == FD_WLOST) return -EPIPE_;
    if (e->type == FD_VIRTUAL) {
        if (e->index >= MAX_OPEN_FILES || !kvirts[e->index].used)
            return -EBADF_;
        struct kvirt *v = &kvirts[e->index];
        char tmp[512];
        int total = v->app ? (int)v->app->size : v->snapshot ? (int)v->snapshot_len :
                    proc_info_text(v->kind, tmp, sizeof tmp);
        if (total < 0)
            return total;
        if (v->off >= (uint32_t)total)
            return 0;
        uint32_t avail = (uint32_t)total - v->off;
        uint32_t n = len < avail ? len : avail;
        if (v->app) {
            int rc = bin_read(v->app, v->off, buf, n);
            if (rc) return rc;
        } else {
            memcpy(buf, (v->snapshot ? v->snapshot : tmp) + v->off, n);
        }
        v->off += n;
        return (long)n;
    }
    if (e->type == FD_FAT) {
        if (e->index >= MAX_OPEN_FILES || !kfiles[e->index].used)
            return -EBADF_;
        struct kfile *slot=&kfiles[e->index];
        if(slot->beyond){
            if(slot->beyond>=f_size(&slot->fil))return 0;
            int rc=fat_position(slot,slot->beyond);if(rc)return rc;
        }
        UINT n = 0;
        FRESULT rc = f_read(&slot->fil, buf, (UINT)len, &n);
        if (rc)
            return map_fr(rc);
        return n;
    }
    if (e->type == FD_PIPE) {
        return pipe_end_read(e, buf, len);
    }
    return e->type == FD_DIR ? -EISDIR_ : -EBADF_;
}

long fd_write(struct proc *p, int fd, const void *buf, uint32_t len)
{
    if (!p || fd < 0 || fd >= MAX_FDS || p->fds[fd].type == FD_NONE)
        return -EBADF_;
    struct pfd *e = &p->fds[fd];
    if (!fd_writable(e))
        return -EBADF_;
    if (e->type == FD_PTM) return ptm_write(p, fd, buf, len);
    if (e->type == FD_UINPUT) {
        if (!tty_device_access(p)) return -EACCES_;
        if (len != sizeof(uint16_t)) return -EINVAL_;
        uint16_t key;
        memcpy(&key,buf,sizeof key);
        int rc=console_virtual_tap(key);
        return rc<0?rc:(long)sizeof key;
    }
    if (e->type == FD_NULL) return (long)len;
#ifdef PIOS_PAN
    if (e->type == FD_AUDIO) return audio_write(buf,len);
#endif
    if (e->type == FD_CONSOLE)
        return tty_console_write(p->tty, buf, len);
    if (e->type == FD_FB) return fb_write(buf, len);
    if (e->type == FD_WFB) return wm_write(p->pid,buf,len);
    if (e->type == FD_WLOST) return -EPIPE_;
    if (e->type == FD_OVERLAY) return overlay_write(buf, len);
    if (e->type == FD_FAT) {
        if (e->index >= MAX_OPEN_FILES || !kfiles[e->index].used)
            return -EBADF_;
        struct kfile *slot=&kfiles[e->index];
        if(!len)return 0;
        if(slot->log_path)return log_write(slot,buf,len);
        if(slot->flags&O_APPEND){
            int rc=fat_position(slot,(uint32_t)f_size(&slot->fil));if(rc)return rc;
        }else if(slot->beyond){
            uint32_t pos=slot->beyond;
            int rc=0;
            if(pos>f_size(&slot->fil))rc=fat_extend(slot,pos);
            if(!rc)rc=fat_position(slot,pos);
            if(rc)return rc;
        }
        UINT n = 0;
        FRESULT rc = f_write(&slot->fil, buf, (UINT)len, &n);
        if (rc) return map_fr(rc);
        return n ? (long)n : -ENOSPC_; /* FatFs signals full media with a short write. */
    }
    if (e->type == FD_PIPE) {
        return pipe_end_write(e, buf, len);
    }
    return e->type == FD_DIR || e->type == FD_VIRTUAL ? -EISDIR_ : -EBADF_;
}

int fd_regular_size(struct proc *p, int fd, uint32_t *size)
{
    if (!p || !size || (unsigned)fd >= MAX_FDS || p->fds[fd].type != FD_FAT)
        return -EBADF_;
    unsigned i = p->fds[fd].index;
    if (i >= MAX_OPEN_FILES || !kfiles[i].used) return -EBADF_;
    *size = f_size(&kfiles[i].fil);
    return 0;
}

long fd_lseek(struct proc *p, int fd, int32_t offset, int whence)
{
    if (!p || fd < 0 || fd >= MAX_FDS || p->fds[fd].type == FD_NONE)
        return -EBADF_;
    struct pfd *e = &p->fds[fd];
    if (e->type == FD_FAT) {
        if (e->index >= MAX_OPEN_FILES || !kfiles[e->index].used)
            return -EBADF_;
        struct kfile *slot=&kfiles[e->index];
        if(slot->log_path)return -EPERM_;
        FIL *f = &slot->fil;
        long long size = (long long)f_size(f);
        long long base;
        if (whence == SEEK_SET_)
            base = 0;
        else if (whence == SEEK_CUR_)
            base = (long long)fat_offset(slot);
        else if (whence == SEEK_END_)
            base = size;
        else
            return -EINVAL_;
        long long pos = base + offset;
        if(pos<0 || pos>INT32_MAX)return -EINVAL_;
        int rc=fat_position(slot,(uint32_t)pos);
        return rc?rc:(long)pos;
    }
    if (e->type == FD_VIRTUAL) {
        if (e->index >= MAX_OPEN_FILES || !kvirts[e->index].used)
            return -EBADF_;
        struct kvirt *v = &kvirts[e->index];
        char tmp[512];
        int total = v->app ? (int)v->app->size : v->snapshot ? (int)v->snapshot_len :
                    proc_info_text(v->kind, tmp, sizeof tmp);
        if (total < 0)
            return total;
        long long base;
        if (whence == SEEK_SET_)
            base = 0;
        else if (whence == SEEK_CUR_)
            base = v->off;
        else if (whence == SEEK_END_)
            base = total;
        else
            return -EINVAL_;
        long long pos = base + offset;
        if (pos < 0 || pos > total)
            return -EINVAL_;
        v->off = (uint32_t)pos;
        return (long)pos;
    }
    return -EINVAL_;
}

static int fd_getdents_meta(struct proc *p, int fd, char *name, uint32_t cap, int exact, struct pios_dirent *entry)
{
    if (!p || fd < 0 || fd >= MAX_FDS || p->fds[fd].type != FD_DIR)
        return -EBADF_;
    struct pfd *e = &p->fds[fd];
    if (e->index >= MAX_OPEN_FILES || !kdirs[e->index].used)
        return -EBADF_;
    if (!name || cap < 2)
        return -EINVAL_;
    struct kdir *d = &kdirs[e->index];
    if (d->kind==KDIR_ROOT && !vfs_virtual_root(d->pos)) {
        if (p->cred.uid) return 0;
        fs_init();
        FRESULT fr=f_opendir(&d->dir,"1:/");
        if (fr==FR_NOT_READY || fr==FR_NO_FILESYSTEM) return 0;
        if (fr) return map_fr(fr);
        d->kind=KDIR_FAT;
        d->card_root=1;
    }
    if (d->kind != KDIR_FAT) {
        static const char *const proc_names[] = {"version", "uptime", "meminfo", "memstat", "sdio",
                                                 "tasks",   "net",    "kmsg", "console-actions", "battery", "charger"
#ifdef PIOS_PAN
                                                 , "audio"
#endif
                                                 };
        const char *s;
        char number[12];
        if (d->kind == KDIR_ROOT) {
            s = vfs_virtual_root(d->pos++);
        } else if (d->kind == KDIR_DEV) {
            static const char *const names[] = {"fb0", "input0", "null", "overlay0", "ptmx", "wm0", "tty", "uinput"
#ifdef PIOS_PAN
                , "audio0", "audioin0", "radio0", "video0"
#endif
            };
            if (d->pos >= sizeof names / sizeof *names) return 0;
            s = names[d->pos++];
        } else if (d->kind == KDIR_BIN) {
            s = bin_name(d->pos++);
            if (!s) return 0;
        } else if (d->kind == KDIR_PID) {
            if (d->pos || !proc_by_pid(d->stat.ino)) return 0;
            ++d->pos;
            s = "status";
        } else {
            unsigned count = sizeof proc_names / sizeof *proc_names;
            if (d->pos < count) s = proc_names[d->pos];
            else {
                int pid = proc_pid_at(d->pos - count);
                if (!pid) return 0;
                snprintf(number, sizeof number, "%d", pid);
                s = number;
            }
            ++d->pos;
        }
        unsigned n = (unsigned)strlen(s);
        if (n + 1 > cap)
            return -ENAMETOOLONG_;
        memcpy(name, s, n + 1);
        if(entry){
            char path[PATH_CAP]="/";
            if(d->kind==KDIR_BIN)strcpy(path,"/bin/");
            else if(d->kind==KDIR_PROC)strcpy(path,"/proc/");
            else if(d->kind==KDIR_DEV)strcpy(path,"/dev/");
            else if(d->kind==KDIR_PID)snprintf(path,sizeof path,"/proc/%u/",(unsigned)d->stat.ino);
            strcat(path,s);
            struct pios_stat st;
            if(!fd_stat(p,path,&st)){entry->ino=st.ino;entry->dev=st.dev;}
        }
        return d->kind == KDIR_ROOT || s == number ? 2 : 1;
    }
    FILINFO info;
    FRESULT rc;
    do { rc=f_readdir(&d->dir,&info); }
    while (!rc && d->card_root && info.fname[0] && !vfs_card_root_entry(info.fname));
    if (rc)
        return map_fr(rc);
    if (!info.fname[0])
        return 0;
    if(entry){entry->ino=info.entry_id;entry->dev=info.volume+1;}
    const char *s = info.fname;
    unsigned slen = (unsigned)strlen(s);
    if (exact) {
        if (slen + 1 > cap) return -ENAMETOOLONG_;
        memcpy(name, s, slen + 1);
        return (info.fattrib & AM_DIR) ? 2 : 1;
    }
    if (slen > 120 && info.altname[0]) {
        s = info.altname;
        slen = (unsigned)strlen(s);
    }
    char tmp[121];
    unsigned outlen = slen;
    if (slen > 120) {
        outlen = 120;
        for (unsigned i = 0; i < outlen; ++i) {
            unsigned char c = (unsigned char)s[i];
            tmp[i] = (i >= 117) ? '.' : (c > 126 || c < 32 ? '?' : (char)c);
        }
    } else {
        for (unsigned i = 0; i < outlen; ++i) {
            unsigned char c = (unsigned char)s[i];
            tmp[i] = (c > 126 || c < 32) ? '?' : (char)c;
        }
    }
    tmp[outlen] = 0;
    if (outlen + 1 > cap)
        return -ENAMETOOLONG_;
    memcpy(name, tmp, outlen + 1);
    return (info.fattrib & AM_DIR) ? 2 : 1;
}

int fd_getdents(struct proc *p,int fd,char *name,uint32_t cap,int exact)
{
    return fd_getdents_meta(p,fd,name,cap,exact,NULL);
}
int fd_readdir(struct proc *p,int fd,struct pios_dirent *entry)
{
    memset(entry,0,sizeof *entry);
    int rc=fd_getdents_meta(p,fd,entry->name,sizeof entry->name,1,entry);
    if(rc>0)entry->kind=(unsigned)rc;
    return rc;
}

int fd_pipe(struct proc *p, int out[2])
{
    if (!p || !out)
        return -EINVAL_;
    struct kpipe *pipe = NULL;
    for (unsigned i = 0; i < MAX_PIPES; ++i) {
        if (!pipes[i].used) {
            pipe = &pipes[i];
            break;
        }
    }
    if (!pipe)
        return -ENOMEM_;
    int rfd = alloc_fd(p);
    if (rfd < 0)
        return rfd;
    uintptr_t page = page_alloc_for(MEM_FS);
    if (!page) {
        free_fd_slot(p, rfd);
        return -ENOMEM_;
    }
    /* Mark the read end before allocating the write end. */
    memset(pipe, 0, sizeof *pipe);
    pipe->used = 1;
    pipe->buf = (uint8_t *)page;
    pipe->readers = 1;
    pipe->writers = 1;
    p->fds[rfd].type = FD_PIPE;
    p->fds[rfd].flags = O_RDONLY;
    p->fds[rfd].index = (uint16_t)(pipe - pipes);
    int wfd = alloc_fd(p);
    if (wfd < 0) {
        free_fd_slot(p, rfd);
        page_free(page);
        memset(pipe, 0, sizeof *pipe);
        return wfd;
    }
    p->fds[wfd].type = FD_PIPE;
    p->fds[wfd].flags = O_WRONLY;
    p->fds[wfd].index = (uint16_t)(pipe - pipes);
    out[0] = rfd;
    out[1] = wfd;
    return 0;
}

/* Transfer both references from a new pipe. No extra writer may survive EOF. */
int fd_pipe_stdio(struct proc *child, int fd, struct pfd *peer)
{
    if ((unsigned)fd > 2 || child->fds[fd].type != FD_CONSOLE) return -EINVAL_;
    int ends[2];
    int rc = fd_pipe(child, ends);
    if (rc) return rc;
    fd_close(child, fd);
    child->fds[fd] = child->fds[ends[fd != 0]];
    *peer = child->fds[ends[fd == 0]];
    free_fd_slot(child, ends[0]);
    free_fd_slot(child, ends[1]);
    return 0;
}
