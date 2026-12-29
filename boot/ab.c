#include "ab.h"
#include "crypto/monocypher.h"

static uint32_t le32(const uint8_t *p)
{
    return p[0] | p[1]<<8 | p[2]<<16 | (uint32_t)p[3]<<24;
}

static int filled(const uint8_t *p, unsigned count, uint8_t value)
{
    while (count--) if (*p++ != value) return 0;
    return 1;
}

/* VITA4AB1 | release | payload bytes | BLAKE2b-256 | EdDSA-BLAKE2b */
int ab_header_ok(const uint8_t *image, uint32_t size, const uint8_t key[32])
{
#ifdef PIOS_NOR_V2
    const char magic[] = "VITA4AB2";
#else
    const char magic[] = "VITA4AB1";
#endif

    if (!image || !key || size <= AB_HEADER || filled(key,32,0)) return 0;
    for (unsigned i=0; i<8; i++) if (image[i]!=magic[i]) return 0;
    if (!le32(image+8) || le32(image+12)!=size-AB_HEADER) return 0;
    return !crypto_eddsa_check(image+48,key,image,48);
}

int ab_verify(const uint8_t *image, uint32_t size, const uint8_t key[32])
{
    uint8_t digest[32];
    if (!ab_header_ok(image,size,key)) return 0;
    crypto_blake2b(digest,32,image+AB_HEADER,size-AB_HEADER);
    return crypto_verify32(digest,image+16)==0;
}

struct ab_slot ab_inspect(const uint8_t *base, uint32_t capacity, const uint8_t key[32])
{
    struct ab_slot bad = {0, INVALID};
    if (!base || capacity<=AB_HEADER+AB_TRAILER || capacity%AB_PAGE) return bad;
    const uint8_t *commit = base+capacity-AB_TRAILER;
    const uint8_t *trial = commit+AB_PAGE, *confirm = trial+AB_PAGE;
    uint32_t len = le32(base+12);
    if (!filled(commit,AB_PAGE,0) || len>capacity-AB_TRAILER-AB_HEADER ||
        !ab_verify(base,len+AB_HEADER,key)) return bad;
    /* A torn trial consumes the attempt. A torn confirmation never promotes. */
    unsigned state = TRIED;
    if (filled(trial,AB_PAGE,0xff) && filled(confirm,AB_PAGE,0xff)) state=PENDING;
    if (filled(trial,AB_PAGE,0) && filled(confirm,AB_PAGE,0)) state=GOOD;
    return (struct ab_slot){le32(base+8),state};
}

int ab_select(struct ab_slot a, struct ab_slot b, int confirmed_only)
{
    int good = a.state==GOOD ? 0 : -1;
    if (b.state==GOOD && (good<0 || b.version>a.version)) good=1;
    if (good<0 || confirmed_only) return good;
    struct ab_slot other = good ? a : b;
    if (other.state==PENDING && other.version>(good ? b : a).version) return 1-good;
    return good;
}

/* Pointer ABI for the host loader and the ARM test harness. */
int ab_choose(const uint8_t *a, const uint8_t *b, uint32_t size,
              const uint8_t *key, int confirmed_only)
{
    return ab_select(ab_inspect(a,size,key),ab_inspect(b,size,key),confirmed_only);
}

static int mark(const struct ab_device *d, unsigned slot, unsigned phase)
{
    static const uint8_t zeros[AB_PAGE];
    uint32_t off = d->capacity - AB_TRAILER + phase * AB_PAGE;
    return filled(d->slot[slot]+off, AB_PAGE, 0xff) &&
           !d->program(slot, off, zeros, AB_PAGE) &&
           filled(d->slot[slot]+off, AB_PAGE, 0);
}

static int read_ram(const void *image, uint32_t offset, uint8_t *dst, uint32_t n)
{
    const uint8_t *src = (const uint8_t *)image + offset;
    for (uint32_t i=0; i<n; ++i) dst[i]=src[i];
    return 0;
}

int ab_install(const struct ab_device *d, const uint8_t *image, uint32_t size)
{
    return image ? ab_install_stream(d,read_ram,image,size) : -1;
}

int ab_install_stream(const struct ab_device *d, ab_read_at read_at,
                      const void *handle, uint32_t size)
{
    uint8_t header[AB_HEADER], page[AB_PAGE], digest[32];
    if (!d || !read_at || !d->erase || !d->program || !d->slot[0] ||
        !d->slot[1] || d->slot[0]==d->slot[1] ||
        d->capacity <= AB_TRAILER || d->capacity % AB_PAGE ||
        size <= AB_HEADER || size > d->capacity-AB_TRAILER ||
        read_at(handle,0,header,AB_HEADER) ||
        !ab_header_ok(header,size,d->key)) return -1;
    /* Do not erase even the inactive bank for a corrupt download. */
    crypto_blake2b_ctx ctx;
    crypto_blake2b_init(&ctx,32);
    for (uint32_t off=AB_HEADER; off<size;) {
        uint32_t n=size-off > AB_PAGE ? AB_PAGE : size-off;
        if (read_at(handle,off,page,n)) return -1;
        crypto_blake2b_update(&ctx,page,n);
        off+=n;
    }
    crypto_blake2b_final(&ctx,digest);
    if (crypto_verify32(digest,header+16)) return -1;
    struct ab_slot a = ab_inspect(d->slot[0],d->capacity,d->key);
    struct ab_slot b = ab_inspect(d->slot[1],d->capacity,d->key);
    int stable = ab_select(a,b,1);
    uint32_t ver = le32(header+8);
    if (stable < 0 || ver <= a.version || ver <= b.version ||
        a.state == PENDING || b.state == PENDING) return -1;
    unsigned target = 1-stable;
    const uint8_t *dst = d->slot[target];
    if (!dst || d->erase(target) || !filled(dst,d->capacity,0xff)) return -1;
    for (uint32_t off=0; off<size;) {
        uint32_t n = size-off > AB_PAGE ? AB_PAGE : size-off;
        /* Pin the authenticated header. A changed source payload will
         * fail mapped readback before the commit page is programmed. */
        uint32_t prefix = off ? 0 : AB_HEADER;
        for (uint32_t i=0; i<prefix; ++i) page[i]=header[i];
        if (read_at(handle,off+prefix,page+prefix,n-prefix) ||
            d->program(target,off,page,n)) return -1;
        off += n;
    }
    if (!ab_verify(dst,size,d->key) || le32(dst+8)!=ver || !mark(d,target,0))
        return -1;
    return target;
}

int ab_load(const struct ab_device *d, uint8_t *ram, uint32_t available, uint32_t *version)
{
    int confirmed;
    return ab_load_boot(d,ram,available,version,&confirmed);
}

/* Aligned native-word reads use the same memory-mapped NOR access as the
 * cold loader's own copy. The signature and copied-payload hash are unchanged.
 * Fall back to byte copies for unaligned caller buffers and arbitrary tail. */
static void copy_payload(uint8_t *ram,const uint8_t *src,uint32_t n)
{
    typedef uint32_t ab_word __attribute__((may_alias));
    uint32_t j=0;
    if(!(((uintptr_t)ram | (uintptr_t)src)&3u)){
        for(;n-j>=4;j+=4)
            *(ab_word *)(void *)(ram+j)=*(const ab_word *)(const void *)(src+j);
    }
    for(;j<n;j++)ram[j]=src[j];
}
#ifdef PIOS_AB_BENCH
/* The RAM-only read-only benchmark calls exactly the production copy. */
void ab_bench_copy(uint8_t *ram,const uint8_t *src,uint32_t n){copy_payload(ram,src,n);}
#endif
int ab_load_boot(const struct ab_device *d, uint8_t *ram, uint32_t available, uint32_t *version, int *confirmed)
{
    return ab_load_boot_observed(d,ram,available,version,confirmed,0);
}
/* Read a bounded metadata snapshot to determine *candidate order* only.
 * Version/length/digest remain untrusted until the manifest signature passes.
 * Full ab_inspect() remains the policy for installation and public queries. */
struct boot_slot {
    struct ab_slot meta;
    uint32_t length;
    uint8_t header[AB_HEADER];
};
static void peek_slot(const uint8_t *base,uint32_t cap,struct boot_slot *out)
{
    out->meta=(struct ab_slot){0,INVALID};
    out->length=0;
    if(!base || cap<=AB_HEADER+AB_TRAILER || cap%AB_PAGE)return;
    const uint8_t *commit=base+cap-AB_TRAILER;
    const uint8_t *trial=commit+AB_PAGE,*confirm=trial+AB_PAGE;
    if(!filled(commit,AB_PAGE,0))return;
    copy_payload(out->header,base,AB_HEADER);
    uint32_t n=le32(out->header+12),version=le32(out->header+8);
    if(!n || !version || n>cap-AB_TRAILER-AB_HEADER)return;
    unsigned state=TRIED;
    if(filled(trial,AB_PAGE,0xff)&&filled(confirm,AB_PAGE,0xff))state=PENDING;
    if(filled(trial,AB_PAGE,0)&&filled(confirm,AB_PAGE,0))state=GOOD;
    out->length=n;
    out->meta=(struct ab_slot){version,state};
}

static int boot_auth(const struct boot_slot *s,const uint8_t *key,ab_boot_observer observer)
{
    if(observer)observer(AB_BOOT_AUTH_BEGIN);
    int ok=ab_header_ok(s->header,s->length+AB_HEADER,key);
    if(observer)observer(AB_BOOT_AUTH_DONE);
    return ok;
}

/* The signed digest covers the exact bytes we will execute. Hashing the
 * source first would repeat the same payload work without adding integrity
 * to the final RAM bytes. If the caller cannot fit a confirmed fallback,
 * still authenticate its physical payload before considering a trial,
 * preserving the old available-buffer and rollback policy. */
static int boot_payload(const struct boot_slot *s,const uint8_t *slot,uint8_t *ram,
                        uint32_t available,ab_boot_observer observer)
{
    const uint8_t *payload=slot+AB_HEADER;
    if(s->length<=available){
        if(observer)observer(AB_BOOT_COPY_BEGIN);
        copy_payload(ram,payload,s->length);
        if(observer)observer(AB_BOOT_COPY_DONE);
        payload=ram;
    }
    uint8_t digest[32];
    if(observer)observer(AB_BOOT_HASH_BEGIN);
    crypto_blake2b(digest,32,payload,s->length);
    if(observer)observer(AB_BOOT_VERIFY_DONE);
    return crypto_verify32(digest,s->header+16)==0;
}

int ab_load_boot_observed(const struct ab_device *d,uint8_t *ram,uint32_t available,
                         uint32_t *version,int *confirmed,ab_boot_observer observer)
{
    if(!confirmed)return -1;
    *confirmed=-1;
    if(!d || !d->key || !ram || !version)return -1;
    struct boot_slot s[2];
    peek_slot(d->slot[0],d->capacity,&s[0]);
    peek_slot(d->slot[1],d->capacity,&s[1]);
    if(observer)observer(AB_BOOT_INSPECT);

    /* Validate the newest candidate GOOD image; if its signature or payload
     * fails, invalidate it locally and try the other GOOD image. Only a
     * proven stable slot may serve as rollback. */
    int good=-1;
    for(unsigned attempt=0;attempt<2;attempt++){
        int i=ab_select(s[0].meta,s[1].meta,1);
        if(i<0)return -1;
        if(boot_auth(&s[i],d->key,observer) &&
           boot_payload(&s[i],d->slot[i],ram,available,observer)){
            good=i;break;
        }
        s[i].meta.state=INVALID;
    }
    if(good<0)return -1;
    *confirmed=good;
    int good_in_ram=s[good].length<=available;
    int other=1-good;
    /* A trial must be newer than the authenticated stable release and fit
     * RAM. Never write a trial marker until its signature AND RAM hash pass. */
    if(s[other].meta.state==PENDING && s[other].meta.version>s[good].meta.version &&
       s[other].length<=available && boot_auth(&s[other],d->key,observer)){
        good_in_ram=0; /* trial copy overwrites the previous verified image */
        if(boot_payload(&s[other],d->slot[other],ram,available,observer) &&
           d->program && mark(d,other,1)){
            *version=s[other].meta.version;return other;
        }
    }
    /* Reuse the previously validated stable RAM image in the ordinary boot.
     * A failed trial may have replaced it; recopy and hash against the pinned
     * signed manifest again (no second EdDSA calculation is needed). */
    if(!good_in_ram){
        if(s[good].length>available ||
           !boot_payload(&s[good],d->slot[good],ram,available,observer))return -1;
    }
    *version=s[good].meta.version;
    return good;
}

int ab_confirm(const struct ab_device *d, unsigned running, uint32_t version)
{
    if (running>1) return -1;
    struct ab_slot s=ab_inspect(d->slot[running],d->capacity,d->key);
    if (s.state!=TRIED || s.version!=version) return -1;
    const uint8_t *trial=d->slot[running]+d->capacity-2*AB_PAGE;
    if (!filled(trial,AB_PAGE,0)) return -1;
    return mark(d,running,2) ? 0 : -1;
}
