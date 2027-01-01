/* Kernel log file. klog() only touches RAM, so it stays usable before the
 * card is mounted and where FAT I/O is unsafe. The main loop appends here. */
#include <stdio.h>
#include <string.h>
#include "pios.h"
#include "pios/proc.h"
#include "pios/release.h"
#include "pios/storage.h"
#include "pios/swap.h"
#include "pios/crash.h"

enum { KMSG_CAP=256*1024, FLUSH_MS=5000, URGENT_MS=250, URGENT=32 };
static const char path[]="1:/var/log/kernel.log", old[]="1:/var/log/kernel.log.1";
static FIL file;
static unsigned active, header, filed, flush_ms;

static int put(const char *s)
{
    UINT n=0, len=strlen(s);
    return f_write(&file,s,len,&n) || n!=len;
}

static FRESULT append(void)
{
    return f_open(&file,path,FA_WRITE|FA_OPEN_APPEND);
}

/* The open file stays usable if a reader holds the older generation. */
static FRESULT rotate(void)
{
    FRESULT rc=f_close(&file);
    if (rc) return rc;
    rc=f_unlink(old);
    if (!rc || rc==FR_NO_FILE) rc=f_rename(path,old);
    return rc && rc!=FR_LOCKED ? rc : append();
}

__attribute__((used, noinline)) void kmsg_flush(void)
{
    unsigned end=log_sequence(), next=filed;
    if (!active || (!header && next==end)) return;
    FRESULT rc=append();
    if (rc==FR_LOCKED) return; /* Being read. RAM keeps the lines for now. */
    if (!rc && f_size(&file)>=KMSG_CAP) rc=rotate();
    if (rc) goto fail;
    char line[64];
    int bad=0;
    if (header) {
        snprintf(line,sizeof line,"--- boot, kernel %u.%u.%u ---\n",release_major(kernel_release),
                 release_minor(kernel_release),release_patch(kernel_release));
        bad=put(line);
    }
    unsigned lost=log_oldest()-next;
    if ((int)lost>0) {
        snprintf(line,sizeof line,"--- %u lines lost ---\n",lost);
        bad|=put(line);
        next+=lost;
    }
    for (;!bad && next!=end;next++) bad=put(log_line(next)) || put("\n");
    if (f_close(&file) || bad) goto fail;
    filed=next;
    header=0;
    return;
fail:
    active=0;
    klog("kmsg","kernel.log","failed");
}

__attribute__((used, noinline)) void kmsg_init(unsigned now)
{
    if (sd_health("kernel.log")) return;
    FRESULT rc=f_mkdir("1:/var");
    if (!rc || rc==FR_EXIST) rc=f_mkdir("1:/var/log");
    if (rc && rc!=FR_EXIST) return;
    active=header=1;
    flush_ms=now;
    kmsg_flush();
}

void kmsg_tick(unsigned now)
{
    unsigned wait=log_sequence()-filed>=URGENT ? URGENT_MS : FLUSH_MS;
    if (!active || now-flush_ms<wait || swap_busy()) return;
    flush_ms=now;
    crash_mark(TRACE_LOG,0);
    kmsg_flush();
}

void kmsg_detach(void)
{
    kmsg_flush();
    active=0;
}

unsigned kmsg_filed(void) { return filed; }
