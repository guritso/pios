/* SC6531E datasheet §13.1.1.82, Vita IV stock board callback 0x20de0.
 * Only PD and the documented voltage byte are modified. Sole ARM9 owner,
 * cooperative context only; never touch ADI from the timer IRQ. */
#include <stdint.h>
#include "pios.h"
#include "pios/proc.h"
#include "pios/storage.h"
#include "pios/vibrator.h"
#include "vibrator.h"
#define REG32(a) (*(volatile uint32_t *)(uintptr_t)(a))
enum {
    ADI_STATUS=0x82000004u, ADI_REQUEST=0x82000008u, ADI_REPLY=0x8200000cu,
    FIFO_EMPTY=1u<<21, FIFO_FULL=1u<<22,
    VIBR_REG=0x544, VIBR_ADDR=0x82001000u+VIBR_REG,
    PD=1u<<8, VOLTAGE=255, FIELDS=PD|VOLTAGE,
    STOCK_CODE=178, RETRY_MS=20
};
static unsigned deadline;
static int enabled=1, pending_off, initialized;
static int fifo(unsigned mask,unsigned expected)
{
    for (unsigned i=0;i<256;i++)
        if ((REG32(ADI_STATUS)&mask)==expected) return 1;
    return 0;
}
static int read_motor(unsigned *value)
{
    if (!fifo(FIFO_EMPTY,FIFO_EMPTY)) return -ETIMEDOUT_;
    REG32(ADI_REQUEST)=VIBR_REG;
    int err=-ETIMEDOUT_;
    for (unsigned i=0;i<256;i++) {
        unsigned reply=REG32(ADI_REPLY);
        if (reply>>31) continue;
        if ((reply>>16)!=VIBR_REG) { err=-EIO_; continue; }
        *value=reply&0xffffu;
        return 0;
    }
    return err;
}
static int write_motor(unsigned *old,unsigned next)
{
    if (!((*old^next)&FIELDS)) return 0;
    if (!fifo(FIFO_FULL,0)) return -ETIMEDOUT_;
    REG32(VIBR_ADDR)=next;
    unsigned got;
    int rc=read_motor(&got);
    if (rc<0) return rc;
    if ((got^next)&FIELDS) return -EIO_;
    *old=got;
    return 0;
}
static int motor_off(void)
{
    unsigned v;
    int rc=read_motor(&v);
    if (!rc) rc=write_motor(&v,v|PD);
    pending_off=rc<0;
    if (pending_off) deadline=uptime_ms+RETRY_MS;
    return rc;
}
__attribute__((noinline)) void vibrator_init(void)
{
    if (initialized || platform!=VITA_BOARD) return;
    initialized=1;
    /* Ensure inherited/uncertain state cannot keep the motor on. */
    (void)motor_off();
    char buf[4];
    int n=sd_read_vibrator_policy(buf,sizeof buf);
    if (n==2 && buf[1]=='\n' && (buf[0]=='0'||buf[0]=='1'))
        enabled=buf[0]=='1';
    else if (n!=-ENOENT_ && n!=-ENODEV_) klog("vibrator","policy","invalid or unavailable; default enabled");
}
__attribute__((noinline)) void vibrator_tick(void)
{
    if (pending_off && (int32_t)(uptime_ms-deadline)>=0)
        (void)motor_off();
}
__attribute__((noinline)) void vibrator_shutdown(void)
{
    if (platform!=VITA_BOARD) return;
    /* Cooperative retry during shutdown before the regulator power-down. */
    for (unsigned i=0;i<4;i++) if (!motor_off()) break;
}
__attribute__((noinline)) int vibrator_control(unsigned op,unsigned value,unsigned reserved)
{
    if (reserved || op>VIBRATE_ENABLE ||
        (op==VIBRATE_PULSE && (!value || value>VIBRATE_MAX_MS)) ||
        (op==VIBRATE_ENABLE && value>1) ||
        ((op==VIBRATE_STATUS||op==VIBRATE_STOP)&&value)) return -EINVAL_;
    if (platform!=VITA_BOARD) return -ENODEV_;
    vibrator_init();
    if (op==VIBRATE_STOP) return motor_off();
    if (op==VIBRATE_ENABLE) {
        if (!value) {
            int rc=motor_off();
            if (rc<0) return rc;
        }
        if ((unsigned)enabled==value) return 0;
        int rc=sd_write_vibrator_policy(value?"1\n":"0\n",2);
        if (rc<0) return rc;
        enabled=value;
        return 0;
    }
    unsigned v;
    int rc=read_motor(&v);
    if (rc<0) return rc;
    if (op==VIBRATE_STATUS)
        return (enabled?VIBRATE_ENABLED:0)|((v&PD)?0:VIBRATE_ACTIVE);
    if (!enabled) return -EACCES_;
    if (pending_off || !(v&PD)) return -EBUSY_;
    /* Stock 2.98V code, never exceed its level. Program while disabled,
       verify before enabling. Set deadline before any possibly posted write. */
    rc=write_motor(&v,(v&~VOLTAGE)|STOCK_CODE);
    if (rc<0) return rc;
    pending_off=1;
    deadline=uptime_ms+value;
    rc=write_motor(&v,v&~PD);
    if (rc<0) (void)motor_off();
    return rc;
}
