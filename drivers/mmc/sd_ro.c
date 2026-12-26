/* SC6531E/Vita IV SDIO0, adapted from the pi-os SD driver. Exclusive
 * owner with bounded SDMA transfers and no data-command retries. */
#include "sd_ro.h"
#include "syscode.h"

#if PI_SD_WRITE_TRIAL && !PI_SD_READ_DMA
#error "PI_SD_WRITE_TRIAL requires PI_SD_READ_DMA"
#endif

#define SD_BASE    0x20700000u
#define AHB_GATE   0x20500080u
#define AHB_RESET  0x20500040u
#define SET_BITS   0x1000u
#define CLR_BITS   0x2000u
#define GATE_SD    0x200u
#define RESET_SD   0x100u
#define SLOT       0x205000b0u
#define SOURCE     0x8d200044u
#define PAD_DAT0   0x8c00009cu
#define PAD_CLK    0x8c0000b0u
#define TIMER      0x8100300cu
#define ADI_FIFO   0x82000004u
#define ADI_QUERY  0x82000008u
#define ADI_REPLY  0x8200000cu
#define SD_VOLT    0x45cu
#define SD_PD      0x460u

enum {
    DMA_ADDRESS=0x00, BLOCK=0x04, ARG=0x08, CMD=0x0c, RESP=0x10, PORT=0x20, STATE=0x24,
    HOST=0x28, CLOCK=0x2c, IRQ=0x30, STATUS_EN=0x34, SIGNAL_EN=0x38,
    INTERNAL=1, STABLE=2, SDCLK=4, RESET_ALL=1u<<24, RESET_LINES=3u<<25,
    CMD_DONE=1, DATA_DONE=2, DMA_BOUNDARY=8, CAP1=0x40, DMA_CAP=1u<<22,
    CMD_TIMEOUT=1u<<16, BUF_READY=1u<<11,
    ERRORS=0x10ff0000u, IRQ_EVENTS=ERRORS|CMD_DONE|DATA_DONE
#ifdef PI_SD_READ_DMA
        |DMA_BOUNDARY
#endif
        ,
    CMD_MS=5, READ_MS=15, RETRIES=80
};

enum phase { OFF, SETTLING, IF_COND, OP_COND, CID, RCA, CSD, SELECT, LENGTH, READY };

/* Diagnostic wire values used by host/dmesg.py. This samples only results
 * the existing command loop already read; no additional MMIO is necessary. */
enum sd_step {
    STEP_NONE, STEP_CLAIM, STEP_PADS, STEP_RAIL, STEP_GATE, STEP_AHB_RESET,
    STEP_MUX, STEP_RESET, STEP_INT_CLOCK, STEP_HOST, STEP_CLOCK_ID,
    STEP_SETTLE, STEP_INTERFACE, STEP_OP_COND, STEP_CID, STEP_RCA, STEP_CSD,
    STEP_CLOCK_DATA, STEP_SELECT, STEP_LENGTH, STEP_READ, STEP_RESTORE, STEP_WRITE
};
enum sd_why {
    WHY_STEP, WHY_CONTROLLER, WHY_STALE_IRQ, WHY_HW_TIMEOUT, WHY_IRQ, WHY_R1,
    WHY_INHIBIT, WHY_CMD_DONE, WHY_FIFO, WHY_DATA_DONE, WHY_IDLE,
    WHY_DEADLINE, WHY_RETRIES, WHY_RESPONSE
};
enum { NO_CMD=63 };
static struct {
    uint8_t step, cmd, why, words;
    uint32_t irq, state, code, sequence;
} sd_fault;

static inline void observestep(enum sd_step step)
{
    sd_fault.step=step;
    sd_fault.cmd=NO_CMD;
    sd_fault.why=WHY_STEP;
    sd_fault.irq=sd_fault.state=0;
}

static inline int observed_error(int rc,enum sd_why why,uint32_t irq,uint32_t state)
{
    sd_fault.why=why;
    sd_fault.irq=irq;
    sd_fault.state=state;
    return rc;
}

static void remember_fault(int result)
{
    if (result>=0 || sd_fault.code)
        return;
    uint32_t irq=sd_fault.irq, state=sd_fault.state;
    sd_fault.code= ((unsigned)(-result)&15u) | (uint32_t)sd_fault.step<<4 |
                   (uint32_t)sd_fault.cmd<<9 | (uint32_t)sd_fault.why<<15 |
                   ((irq>>16)&255u)<<19 | ((irq>>28)&1u)<<27 |
                   (state&3u)<<28 | ((state>>11)&1u)<<30 | (irq&1u)<<31;
    if (!++sd_fault.sequence) ++sd_fault.sequence;
}

__attribute__((used,noinline))
uint32_t sd_ro_fault(uint32_t *sequence)
{
    if (sequence)
        *sequence=sd_fault.sequence;
    return sd_fault.code;
}
static struct {
    enum phase phase;
    uint32_t source, slot, pad, since, last, rca, blocks;
    int status;
    unsigned gated, configured, rail, v2, hc, retries, ticks;
} card = {.status=SD_RO_NOT_READY};

#ifdef PI_SD_READ_DMA
/* Aligned bounce. Even a misbehaving reader cannot DMA to
 * the caller's address. No scatter/gather or boundary continuation. */
static uint8_t sd_dma_sector[512*SD_BATCH] __attribute__((aligned(4096)));
#endif

static inline uint32_t rd(uint32_t a) { return *(volatile uint32_t *)(uintptr_t)a; }
static inline void wr(uint32_t a,uint32_t v) { *(volatile uint32_t *)(uintptr_t)a=v; }

static int wait_bits(uint32_t a, uint32_t mask, uint32_t expected)
{
    for (unsigned n=0;n<4096;++n)
        if ((rd(a)&mask)==expected) return 1;
    return 0;
}

static int field(uint32_t a, uint32_t mask, uint32_t v)
{
    wr(a,(rd(a)&~mask)|(v&mask));
    return (rd(a)&mask)==(v&mask);
}

/* Only the SD power-down bit is writable; never program voltage, charger
 * or ADC. The reply must echo the requested ADI register. */
static int analog(uint32_t reg, uint32_t *value)
{
    if (!wait_bits(ADI_FIFO,1u<<21,1u<<21)) return 0;
    wr(ADI_QUERY,reg);
    for (unsigned n=0;n<4096;++n) {
        uint32_t word=rd(ADI_REPLY);
        if (word>>31) continue;
        if ((word>>16)!=reg) return 0;
        *value=word&65535;
        return 1;
    }
    return 0;
}

static int power_down(unsigned pd)
{
    uint32_t value;
    if (!wait_bits(ADI_FIFO,1u<<22,0)) return 0;
    wr(0x82001000u+SD_PD,pd&1);
    return analog(SD_PD,&value) && value==pd;
}

static void reset_host(void)
{
    wr(AHB_RESET+SET_BITS,RESET_SD);
    for (volatile int i=0;i<1000;++i) {}
    wr(AHB_RESET+CLR_BITS,RESET_SD);
    for (volatile int i=0;i<1000;++i) {}
}

static int reset_lines(uint32_t bits)
{
    wr(SD_BASE+CLOCK,rd(SD_BASE+CLOCK)|bits);
    return wait_bits(SD_BASE+CLOCK,bits,0);
}

static int speed(unsigned divisor)
{
    /* SDCLK stopped during divider change; timeout exponent 14. */
    uint32_t v=(14u<<16)|(divisor<<8)|INTERNAL;
    wr(SD_BASE+CLOCK,rd(SD_BASE+CLOCK)&~SDCLK);
    wr(SD_BASE+CLOCK,v);
    if (!wait_bits(SD_BASE+CLOCK,STABLE,STABLE)) return 0;
    wr(SD_BASE+CLOCK,v|SDCLK);
    return (rd(SD_BASE+CLOCK)&0xff07u)==((divisor<<8)|7u);
}

static int claim(void)
{
    observestep(STEP_CLAIM);
    if (sys_data.chip_id!=0x65620001u) return SD_RO_PLATFORM;
    if ((rd(AHB_GATE)&GATE_SD) || (rd(AHB_RESET)&RESET_SD)) return SD_RO_BUSY;
    observestep(STEP_PADS);
    /* Board table already selected SD: D0..3 and CMD, then CLK.
     * Never force a mux over a GPIO or a different board profile. */
    for (unsigned i=0;i<5;++i)
        if (rd(PAD_DAT0+i*4)!=0x3084) return SD_RO_PLATFORM;
    card.pad=rd(PAD_CLK);
    if (card.pad!=0x2001 && card.pad!=0x2081) return SD_RO_PLATFORM;

    uint32_t voltage, pd;
    observestep(STEP_RAIL);
    if (!analog(SD_VOLT,&voltage) || (voltage!=180 && voltage!=210) ||
        !analog(SD_PD,&pd) || pd>1) return SD_RO_POWER;
    card.source=rd(SOURCE)&7;
    card.slot=rd(SLOT)&3;
    card.gated=1;
    observestep(STEP_GATE);
    wr(AHB_GATE+SET_BITS,GATE_SD);
    if (!wait_bits(AHB_GATE,GATE_SD,GATE_SD)) return SD_RO_IO;
    observestep(STEP_AHB_RESET);
    reset_host();
    if (rd(AHB_RESET)&RESET_SD) return SD_RO_RESTORE;

    card.configured=1;
    observestep(STEP_MUX);
    if (!field(SLOT,3,0) || !field(SOURCE,7,2)) return SD_RO_IO;
    observestep(STEP_RESET);
    if (!reset_lines(RESET_ALL)) return SD_RO_IO;
    observestep(STEP_INT_CLOCK);
    wr(SD_BASE+CLOCK,INTERNAL);
    if (!wait_bits(SD_BASE+CLOCK,STABLE,STABLE)) return SD_RO_IO;
    observestep(STEP_RESET);
    if (!reset_lines(RESET_ALL)) return SD_RO_IO;
    observestep(STEP_AHB_RESET);
    reset_host();
    if (rd(AHB_RESET)&RESET_SD) return SD_RO_RESTORE;
    observestep(STEP_HOST);
    wr(SD_BASE+SIGNAL_EN,0);
#ifdef PI_SD_READ_DMA
    if (!field(SD_BASE+HOST,0x18,0))
        return SD_RO_IO;
#endif
    if (!field(SD_BASE+HOST,0x26,0) || !field(PAD_CLK,0xc0,0x80)) return SD_RO_IO;
    if (pd) {
        observestep(STEP_RAIL);
        card.rail=1; /* Also restore if the write went through but ACK was lost. */
        if (!power_down(0)) return SD_RO_POWER;
    }
    observestep(STEP_CLOCK_ID);
    if (!speed(0x40)) return SD_RO_IO;
    card.since=rd(TIMER);
    card.phase=SETTLING;
    card.ticks=card.retries=card.v2=card.hc=0;
    return SD_RO_PENDING;
}

static int release(int result)
{
    int restored=1;
    card.blocks=0;
    card.phase=OFF;
    if (card.configured) {
        if ((rd(AHB_GATE)&GATE_SD) && !(rd(AHB_RESET)&RESET_SD)) {
            wr(SD_BASE+STATUS_EN,0);
            wr(SD_BASE+CLOCK,0);
            reset_host();
            restored &= !(rd(AHB_RESET)&RESET_SD);
        } else restored=0;
        restored &= field(PAD_CLK,0xc0,card.pad);
        restored &= field(SOURCE,7,card.source);
        restored &= field(SLOT,3,card.slot);
    }
    if (card.gated) {
        wr(AHB_GATE+CLR_BITS,GATE_SD);
        restored &= wait_bits(AHB_GATE,GATE_SD,0);
    }
    if (card.rail) restored &= power_down(1);
    card.gated=card.configured=card.rail=0;
    if (!restored || card.status==SD_RO_RESTORE) {
        result=SD_RO_RESTORE;
        if (!sd_fault.code) {
            observestep(STEP_RESTORE);
            remember_fault(result);
        }
    }
    card.status=result;
    return result;
}

int sd_ro_close(void)
{
    if (release(SD_RO_NOT_READY)==SD_RO_RESTORE) return SD_RO_RESTORE;
    return SD_RO_OK;
}

int sd_ro_status(void) { return card.status; }
__attribute__((used,noinline)) uint32_t sd_ro_sectors(void) { return card.phase==READY ? card.blocks : 0; }

/* No raw command API. This path transfers only a single-block CMD17 read.
 * The time budget is shared by inhibit, response, 128 words and completion.
 * A second bound catches even a stalled timer. */
static int command(unsigned n, uint32_t arg, uint8_t *dst, uint32_t *response)
{
    enum {
        RESP_136=1, RESP_48=2, RESP_BUSY=3, CRC=8, INDEX=16, DATA=32,
        CHECKED=RESP_48|CRC|INDEX
    };
    const uint32_t data=dst!=0;
    uint32_t flags, errors=ERRORS, r=0, state=0, status=0;
    sd_fault.cmd=(uint8_t)n;
    sd_fault.why=WHY_STEP;
    sd_fault.irq=sd_fault.state=0;
    sd_fault.words=0;
    switch (n) {
    case 0:  flags=0; errors=0; break;
    case 2: case 9: flags=RESP_136|CRC; errors&=~(1u<<19); break; /* R2: no index */
    case 3: case 8: case 16: case 55: flags=CHECKED; break; /* R6/R7/R1 */
#if PI_SD_WRITE_TRIAL
    case 13: flags=CHECKED; break; /* R1: post-write progress */
#endif
    case 41: flags=RESP_48; errors&=~((1u<<17)|(1u<<19)); break;
    case 7:  flags=RESP_BUSY|CRC|INDEX; break; /* R1b */
    case 17: flags=CHECKED|DATA; break; /* data present + checked R1 */
    default: return SD_RO_UNSUPPORTED;
    }
    if ((n==17)!=data) return SD_RO_IO;
    /* Do not touch a clock-gated controller after an interrupted session. */
    if (!(rd(AHB_GATE)&GATE_SD) || (rd(AHB_RESET)&RESET_SD))
        return observed_error(SD_RO_RESTORE,WHY_CONTROLLER,0,0);
#ifdef PI_SD_READ_DMA
    const uintptr_t bounce=(uintptr_t)sd_dma_sector;
    const unsigned dma=data!=0;
    if (dma && (!(rd(SD_BASE+CAP1)&DMA_CAP) || bounce<0x14000000u ||
                bounce+512>0x14374000u || (bounce&511)))
        return observed_error(SD_RO_UNSUPPORTED,WHY_CONTROLLER,0,0);
#else
    const unsigned dma=0;
#endif
    const uint32_t start=rd(TIMER);
    unsigned timeout=dst ? READ_MS : CMD_MS, sent=0, done=0, count=0;
    for (unsigned poll=0;poll<65536 && rd(TIMER)-start<timeout;++poll) {
        if (!sent) {
            state=rd(SD_BASE+STATE);
            if (state&3) continue;
            wr(SD_BASE+STATUS_EN,0);
            wr(SD_BASE+IRQ,IRQ_EVENTS);
            status=rd(SD_BASE+IRQ);
            if (status&(IRQ_EVENTS|0x8000u))
                return observed_error(SD_RO_IO,WHY_STALE_IRQ,status,state);
            wr(SD_BASE+STATUS_EN,errors|CMD_DONE|DATA_DONE|(dma ? DMA_BOUNDARY : 0));
#ifdef PI_SD_READ_DMA
            if (dma) {
                clean_invalidate_dcache_range(sd_dma_sector,sd_dma_sector+512);
                wr(SD_BASE+DMA_ADDRESS,(uint32_t)bounce);
            }
#endif
            if (dst) wr(SD_BASE+BLOCK,(1u<<16)|(dma ? 7u<<12 : 0u)|512u);
            wr(SD_BASE+ARG,arg);
            wr(SD_BASE+CMD,(n<<24)|(flags<<16)|(dst ? 16u : 0u)|dma);
            sent=1;
            continue;
        }
        status=rd(SD_BASE+IRQ);
        if (status&(ERRORS|0x8000u)) {
            if ((status&ERRORS)==CMD_TIMEOUT && reset_lines(RESET_LINES))
                return observed_error(SD_RO_NO_REPLY,WHY_HW_TIMEOUT,status,state);
            return observed_error(SD_RO_IO,WHY_IRQ,status,state);
        }
        if (dma && (status&DMA_BOUNDARY))
            return observed_error(SD_RO_IO,WHY_CONTROLLER,status,state);
        if (!done) {
            if (!(status&CMD_DONE)) continue;
            done=1;
            r=rd(SD_BASE+RESP);
            if ((n==7 || n==16 || n==17 || n==55) && (r&0xfff9a008u))
                return observed_error(SD_RO_IO,WHY_R1,status,state);
        }
        if (dst && !dma && count<512) {
            state=rd(SD_BASE+STATE);
            if (!(state&BUF_READY)) continue;
            uint32_t v=rd(SD_BASE+PORT);
            for (unsigned k=0;k<4;++k) dst[count++]=(uint8_t)(v>>(k*8));
            continue;
        }
        if (dst && !(status&DATA_DONE)) continue;
        state=rd(SD_BASE+STATE);
        if (state&3) continue;
#ifdef PI_SD_READ_DMA
        if (dma) {
            clean_invalidate_dcache_range(sd_dma_sector,sd_dma_sector+512);
            for (unsigned i=0;i<512;++i)
                dst[i]=sd_dma_sector[i];
        }
#endif
        if (response) *response=r;
        return SD_RO_OK;
    }
    sd_fault.words=count/4;
    enum sd_why why=!sent ? WHY_INHIBIT : !done ? WHY_CMD_DONE :
                    data && !dma && count<512 ? WHY_FIFO :
                    data && !(status&DATA_DONE) ? WHY_DATA_DONE : WHY_IDLE;
    return observed_error(SD_RO_IO,why,status,state);
}

/* R2 is left without CRC/end byte: CSD bit k is raw bit k-8. Reject
 * inconsistent addressing and a capacity that cannot fit the FS API. */
static uint32_t capacity(uint32_t b, uint32_t c, uint32_t d, unsigned hc)
{
    unsigned version=(d>>22)&3, len=(c>>8)&15;
    if (hc) {
        uint32_t size=(b>>8)&0x3fffff;
        if (version!=1 || len!=9 || size==0x3fffff) return 0;
        return (size+1)<<10;
    }
    if (version || len<9 || len>11) return 0;
    uint32_t size=((c&3)<<10)|(b>>22);
    return (size+1)<<(len+((b>>7)&7)-7);
}

static int advance(void)
{
    uint32_t r;
    int ret;
    if (card.phase==OFF) return claim();
    if (card.phase==READY) return SD_RO_OK;
    uint32_t now=rd(TIMER);
    static const uint8_t step[]={
        [SETTLING]=STEP_SETTLE,[IF_COND]=STEP_INTERFACE,[OP_COND]=STEP_OP_COND,
        [CID]=STEP_CID,[RCA]=STEP_RCA,[CSD]=STEP_CSD,[SELECT]=STEP_SELECT,[LENGTH]=STEP_LENGTH
    };
    observestep(card.phase<=LENGTH ? step[card.phase] : STEP_NONE);
    if (++card.ticks>4096 || now-card.since>=3000)
        return observed_error(SD_RO_IO,WHY_DEADLINE,0,0);
    switch (card.phase) {
    case SETTLING:
        if (now-card.since<350) return SD_RO_PENDING;
        if ((ret=command(0,0,0,0))) return ret;
        card.phase=IF_COND;
        break;
    case IF_COND:
        ret=command(8,0x1aa,0,&r);
        if (!ret && r!=0x1aa) return observed_error(SD_RO_UNSUPPORTED,WHY_RESPONSE,0,0);
        if (ret && ret!=SD_RO_NO_REPLY) return ret;
        card.v2=!ret; /* Only a genuine hardware CMD8 timeout permits v1. */
        card.phase=OP_COND;
        break;
    case OP_COND:
        if (card.retries && now-card.last<20) return SD_RO_PENDING;
        if (card.retries++>=RETRIES)
            return observed_error(SD_RO_NO_REPLY,WHY_RETRIES,0,0);
        card.last=now;
        if ((ret=command(55,0,0,&r))) return ret;
        if (!(r&32)) return observed_error(SD_RO_UNSUPPORTED,WHY_RESPONSE,0,0);
        if ((ret=command(41,0xff8000u|(card.v2<<30),0,&r))) return ret;
        if (!(r>>31)) return SD_RO_PENDING;
        if (!(r&0xff8000) || (!card.v2 && (r&(1u<<30))))
            return observed_error(SD_RO_UNSUPPORTED,WHY_RESPONSE,0,0);
        card.hc=(r>>30)&1;
        card.phase=CID;
        break;
    case CID:
        if ((ret=command(2,0,0,0))) return ret;
        card.phase=RCA;
        break;
    case RCA:
        if ((ret=command(3,0,0,&r))) return ret;
        card.rca=r&0xffff0000u;
        if (!card.rca || (r&0xe000)) return observed_error(SD_RO_IO,WHY_RESPONSE,0,0);
        card.phase=CSD;
        break;
    case CSD:
        if ((ret=command(9,card.rca,0,0))) return ret;
        card.blocks=capacity(rd(SD_BASE+RESP+4),rd(SD_BASE+RESP+8),
                             rd(SD_BASE+RESP+12),card.hc);
        if (!card.blocks) return observed_error(SD_RO_UNSUPPORTED,WHY_RESPONSE,0,0);
        observestep(STEP_CLOCK_DATA);
        if (!speed(2)) return SD_RO_IO; /* 48 MHz / 4, one data line. */
        card.phase=SELECT;
        break;
    case SELECT:
        if ((ret=command(7,card.rca,0,0))) return ret;
        card.phase=card.hc ? READY : LENGTH;
        break;
    case LENGTH:
        if ((ret=command(16,512,0,0))) return ret;
        card.phase=READY;
        break;
    default: return SD_RO_IO;
    }
    return card.phase==READY ? SD_RO_OK : SD_RO_PENDING;
}

int sd_ro_init(void)
{
    if (card.status==SD_RO_RESTORE) return SD_RO_RESTORE;
    if (card.phase==OFF) sd_fault.code=0;
    int result=advance();
    if (result<0) {
        remember_fault(result);
        return release(result);
    }
    return card.status=result;
}

int sd_ro_read(void *ctx, uint32_t lba, uint8_t dst[512])
{
    (void)ctx;
    if (card.phase!=READY) return card.status<0 ? card.status : SD_RO_NOT_READY;
    if (!dst || lba>=card.blocks || (!card.hc && lba>(UINT32_MAX>>9)))
        return card.status=SD_RO_RANGE;
    observestep(STEP_READ);
    const uint32_t address=card.hc ? lba : lba<<9;
    int result=command(17,address,dst,0);
    if (result) {
        remember_fault(result);
        return release(result);
    }
    return card.status=SD_RO_OK;
}

#if PI_SD_WRITE_TRIAL
/* CMD24 may already have changed the card
 * when an error occurs. One sector, one launch, never retry or resume DMA. */
enum { SD_WRITE_MS=300, SD_WRITE_POLLS=1u<<21, SD_WRITE_R1_ERROR=0xfff9e088u };
static int sd_write_one(uint32_t address,const uint8_t src[512])
{
    sd_fault.cmd=24;
    const uintptr_t bounce=(uintptr_t)sd_dma_sector;
    if (!(rd(AHB_GATE)&GATE_SD) || (rd(AHB_RESET)&RESET_SD))
        return observed_error(SD_RO_RESTORE,WHY_CONTROLLER,0,0);
    if (!(rd(SD_BASE+CAP1)&DMA_CAP) || (rd(SD_BASE+HOST)&0x18u) ||
        bounce<0x14000000u || bounce+512>0x14374000u || (bounce&511u))
        return observed_error(SD_RO_UNSUPPORTED,WHY_CONTROLLER,0,0);

    const uint32_t start=rd(TIMER);
    uint32_t state=0,status=0;
    unsigned sent=0,seen_response=0,complete=0;
    for (unsigned i=0;i<SD_WRITE_POLLS && rd(TIMER)-start<SD_WRITE_MS;++i) {
        state=rd(SD_BASE+STATE);
        if (!sent) {
            if (state&3) continue;
            wr(SD_BASE+STATUS_EN,0);
            wr(SD_BASE+IRQ,IRQ_EVENTS);
            status=rd(SD_BASE+IRQ);
            if (status&(IRQ_EVENTS|0x8000u))
                return observed_error(SD_RO_IO,WHY_STALE_IRQ,status,state);
            for (unsigned j=0;j<512;++j)
                sd_dma_sector[j]=src[j];
            clean_invalidate_dcache_range(sd_dma_sector,sd_dma_sector+512);
            wr(SD_BASE+STATUS_EN,ERRORS|CMD_DONE|DATA_DONE|DMA_BOUNDARY);
            wr(SD_BASE+DMA_ADDRESS,(uint32_t)bounce);
            wr(SD_BASE+BLOCK,(1u<<16)|(7u<<12)|512u);
            wr(SD_BASE+ARG,address);
            /* Checked R1 + data present; direction 0 is host-to-card. */
            wr(SD_BASE+CMD,(24u<<24)|(58u<<16)|1u);
            sent=1;
            continue;
        }

        status=rd(SD_BASE+IRQ);
        if (status&(ERRORS|0x8000u|DMA_BOUNDARY))
            return observed_error(SD_RO_IO,status&DMA_BOUNDARY ?
                                  WHY_CONTROLLER : WHY_IRQ,status,state);
        if (!seen_response && (status&CMD_DONE)) {
            if (rd(SD_BASE+RESP)&SD_WRITE_R1_ERROR)
                return observed_error(SD_RO_IO,WHY_R1,status,state);
            seen_response=1;
        }
        if (seen_response && (status&DATA_DONE) && !(state&3)) {
            complete=1;
            break;
        }
    }
    if (!complete)
        return observed_error(SD_RO_IO,!sent ? WHY_INHIBIT : !seen_response ? WHY_CMD_DONE :
                              !(status&DATA_DONE) ? WHY_DATA_DONE : WHY_IDLE,status,state);

    /* Transfer complete alone need not mean NAND programming completed.
     * The same elapsed-time budget covers repeated read-only CMD13 polls. */
    for (unsigned i=0;i<256 && rd(TIMER)-start<SD_WRITE_MS;++i) {
        uint32_t r=0;
        int result=command(13,card.rca,0,&r);
        if (result) return result;
        if (r&SD_WRITE_R1_ERROR)
            return observed_error(SD_RO_IO,WHY_R1,rd(SD_BASE+IRQ),rd(SD_BASE+STATE));
        if ((r&0x1f00u)==0x0900u) return SD_RO_OK; /* READY_FOR_DATA + TRAN */
    }
    return observed_error(SD_RO_IO,WHY_DEADLINE,rd(SD_BASE+IRQ),rd(SD_BASE+STATE));
}

int sd_trial_write(void *ctx,uint32_t lba,const uint8_t src[512])
{
    (void)ctx;
    if (card.phase!=READY) return card.status<0 ? card.status : SD_RO_NOT_READY;
    if (!src || lba>=card.blocks || (!card.hc && lba>(UINT32_MAX>>9)))
        return card.status=SD_RO_RANGE;
    observestep(STEP_WRITE);
    int result=sd_write_one(card.hc ? lba : lba<<9,src);
    if (result) {
        remember_fault(result);
        return release(result);
    }
    return card.status=SD_RO_OK;
}
#endif

#if PI_SD_WRITE_TRIAL
/* One SDMA region, block count enabled and Auto CMD12. Never resume a
 * partial transfer. Do not touch the caller's source until readback ends. */
enum { MULTI_MODE=0x27, AUTO_CMD_ERR=1u<<24, MULTI_ERRORS=ERRORS|AUTO_CMD_ERR };
static struct {
    uint32_t address, since;
    unsigned count, polls, checks;
    enum { IDLE, WRITING, PROGRAMMING, READING } phase;
    const uint8_t *src;
    uint8_t *dst;
} batch;

static int batch_fail(enum sd_why why, unsigned irq, unsigned state)
{
    batch.phase=IDLE;
    remember_fault(observed_error(SD_RO_IO,why,irq,state));
    return release(SD_RO_IO);
}

static int batch_launch(int write)
{
    unsigned cmd=write ? 25 : 18;
    observestep(write ? STEP_WRITE : STEP_READ);
    sd_fault.cmd=cmd;
    if (!(rd(AHB_GATE)&GATE_SD) || (rd(AHB_RESET)&RESET_SD))
        return batch_fail(WHY_CONTROLLER,0,0);
    unsigned state=rd(SD_BASE+STATE);
    uintptr_t addr=(uintptr_t)sd_dma_sector;
    if (!(rd(SD_BASE+CAP1)&DMA_CAP) || (rd(SD_BASE+HOST)&0x18u) ||
        addr<0x14000000u || addr+sizeof sd_dma_sector>0x14374000u ||
        (addr&4095) || (state&3))
        return batch_fail(WHY_CONTROLLER,0,state);
    wr(SD_BASE+STATUS_EN,0);
    wr(SD_BASE+IRQ,IRQ_EVENTS|AUTO_CMD_ERR);
    unsigned status=rd(SD_BASE+IRQ);
    if (status&(IRQ_EVENTS|AUTO_CMD_ERR|0x8000u))
        return batch_fail(WHY_STALE_IRQ,status,state);
    if (write)
        for (unsigned j=0;j<batch.count*512;++j) sd_dma_sector[j]=batch.src[j];
    clean_invalidate_dcache_range(sd_dma_sector,sd_dma_sector+batch.count*512);
    batch.phase=write ? WRITING : READING;
    batch.since=rd(TIMER);
    batch.polls=0;
    wr(SD_BASE+STATUS_EN,MULTI_ERRORS|CMD_DONE|DATA_DONE|DMA_BOUNDARY);
    wr(SD_BASE+DMA_ADDRESS,addr);
    wr(SD_BASE+BLOCK,(batch.count<<16)|(7u<<12)|512u);
    wr(SD_BASE+ARG,batch.address);
    wr(SD_BASE+CMD,(cmd<<24)|(58u<<16)|MULTI_MODE|(write ? 0 : 16));
    return SD_RO_PENDING;
}

int sd_batch_start(uint32_t lba,unsigned count,const uint8_t *src,uint8_t *dst)
{
    if (batch.phase!=IDLE) return SD_RO_BUSY;
    if (card.phase!=READY) return SD_RO_NOT_READY;
    if ((!src)==(!dst) || count<2 || count>SD_BATCH || lba>=card.blocks ||
        count>card.blocks-lba || (!card.hc && lba+count-1>(UINT32_MAX>>9)))
        return SD_RO_RANGE;
    batch.address=card.hc ? lba : lba<<9;
    batch.count=count;
    batch.checks=0;
    batch.src=src;
    batch.dst=dst;
    return batch_launch(src!=0);
}

int sd_batch_poll(void)
{
    if (batch.phase==IDLE) return SD_RO_NOT_READY;
    if (!(rd(AHB_GATE)&GATE_SD) || (rd(AHB_RESET)&RESET_SD))
        return batch_fail(WHY_CONTROLLER,0,0);
    unsigned state=rd(SD_BASE+STATE), status=rd(SD_BASE+IRQ);
    if (status&(MULTI_ERRORS|0x8000u|DMA_BOUNDARY))
        return batch_fail(WHY_IRQ,status,state);
    if (batch.phase!=PROGRAMMING && (status&CMD_DONE) &&
        (rd(SD_BASE+RESP)&SD_WRITE_R1_ERROR))
        return batch_fail(WHY_R1,status,state);
    if (batch.phase!=PROGRAMMING && (status&3)==3 && !(state&3)) {
        if (batch.phase==READING) {
            clean_invalidate_dcache_range(sd_dma_sector,sd_dma_sector+batch.count*512);
            for (unsigned i=0;i<batch.count*512;++i) {
                if (batch.dst) batch.dst[i]=sd_dma_sector[i];
                else if (sd_dma_sector[i]!=batch.src[i])
                    return batch_fail(WHY_RESPONSE,status,state);
            }
            batch.phase=IDLE;
            return SD_RO_OK;
        }
        batch.phase=PROGRAMMING;
    }
    if (batch.phase==PROGRAMMING) {
        uint32_t r=0;
        if (command(13,card.rca,0,&r) || (r&SD_WRITE_R1_ERROR))
            return batch_fail(WHY_R1,status,state);
        if ((r&0x1f00u)==0x0900u) return batch_launch(0);
        if (++batch.checks>=256) return batch_fail(WHY_DEADLINE,status,state);
    }
    if (++batch.polls>=SD_WRITE_POLLS ||
        rd(TIMER)-batch.since >= (batch.phase==READING ? READ_MS*SD_BATCH : SD_WRITE_MS))
        return batch_fail(WHY_DEADLINE,status,state);
    return SD_RO_PENDING;
}
#endif
