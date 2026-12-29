#include <stdio.h>
#include "pios.h"
#include <string.h>
#include "pios/proc.h"
#include "pios/storage.h"

/* Serialize mutations during a transfer. Publish only after both handles close.
 * Keep a cross-volume source until the target has been synced and published. */
static struct {
    FIL src, dst;
    char from[PATH_CAP], to[PATH_CAP], stage[PATH_CAP];
    unsigned done, total;
    int active, move, code;
    const char *result;
} job;

int copy_busy(void) { return job.active; }

void copy_status(char *out)
{
    sprintf(out, "%s %u/%u",
            job.active   ? "copy"
            : job.result ? job.result
                         : "idle",
            job.done, job.total);
}

static void finish(int code)
{
    FRESULT a = f_close(&job.dst);
    FRESULT b = f_close(&job.src);
    if (!code && (a || b))
        code = fs_errno(a ? a : b);
    if (!code) {
        FRESULT rc = f_rename(job.stage, job.to);
        if (rc)
            code = fs_errno(rc);
    }
    if (code) {
        /* Do not issue compensating writes to a failed or replaced medium. */
        if (!a && !b)
            f_unlink(job.stage);
    } else if (job.move && f_unlink(job.from)) {
        code = 2;
    }
    job.code = code;
    job.result = code == 0   ? "OK"
                 : code == 2 ? "copied, source retained"
                             : errno_text(code);
    klog("fs", "copy", job.result);
    job.active = 0;
}

void copy_tick(void)
{
    if (!job.active)
        return;
    /* The destination is a new file. At a cluster boundary we can wait
     * for free space discovery without consuming or replaying input. */
    FATFS *fs = job.dst.obj.fs;
    if (job.dst.obj.scratch && fs->scratch_root && fs->scratch_left &&
        job.done < job.total && job.done % (512u * fs->csize) == 0) {
        int ready = f_scratch_reserve(fs, 128);
        if (ready < 0) {
            finish(-EIO_);
            return;
        }
        if (!ready && fs->scratch_remaining)
            return;
    }
    BYTE buf[512];
    UINT n, w;
    FRESULT rc = f_read(&job.src, buf, sizeof buf, &n);
    if (rc || (!n && job.done != job.total)) {
        finish(-EIO_);
        return;
    }
    if (n) {
        rc = f_write(&job.dst, buf, n, &w);
        if (rc || w != n) {
            finish(rc ? fs_errno(rc) : -ENOSPC_);
            return;
        }
        job.done += n;
    }
    if (job.done == job.total)
        finish(0);
}

int copy_begin(const char *from, const char *to, int move)
{
    if (job.active)
        return -EBUSY_;
    unsigned prefix = (unsigned)(strrchr(to, '/') - to + 1);
    if (prefix + 13 > sizeof job.stage)
        return -ENAMETOOLONG_;
    FRESULT rc = f_open(&job.src, from, FA_READ);
    if (rc)
        return fs_errno(rc);
    memcpy(job.stage, to, prefix);
    for (unsigned i = 0; i < 32; i++) {
        sprintf(job.stage + prefix, "PST%u.TMP", i);
        rc = f_open(&job.dst, job.stage, FA_CREATE_NEW | FA_WRITE);
        if (rc != FR_EXIST)
            break;
    }
    if (rc) {
        f_close(&job.src);
        return fs_errno(rc);
    }
    strcpy(job.from, from);
    strcpy(job.to, to);
    job.total = (unsigned)f_size(&job.src);
    job.done = 0;
    job.move = move;
    job.code = 0;
    job.result = NULL;
    job.active = 1;
    copy_tick();
    if (job.active)
        return 0;
    return job.code == 0 ? 1 : job.code;
}

const char *copy_start(const char *from, const char *to, int move)
{
    int rc = copy_begin(from, to, move);
    if (rc == 0)
        return "queued: jobs";
    if (rc > 0)
        return rc == 2 ? "copied, source retained" : "OK";
    return errno_text(rc);
}
