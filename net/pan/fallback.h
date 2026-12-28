/* Rotation only runs between PAN attempts, after the previous ACL closes.
 * Keep the preferred destination independent from the current radio peer. */
#define FALLBACK_PATH (pan_paths->fallback)
#define FALLBACK_BAK (pan_paths->fallback_bak)
static bd_addr_t preferred;
static uint32_t lease_start;
static int awaiting_lease;
static int fallback_enabled, fallback_next, fallback_active, prefer_next, fallback_error;

static void fallback_init(void)
{
    FILINFO info;
    uint8_t flag;
    if (f_stat(FALLBACK_PATH,&info)==FR_NO_FILE)
        f_rename(FALLBACK_BAK,FALLBACK_PATH);
    fallback_enabled=fat_read_record(FALLBACK_PATH,&flag,1)==1 && flag=='1';
    if (selected) memcpy(preferred,nap,6);
}

static int can_rotate(void)
{
    return fallback_enabled && bonds && bonds->next && bond_find(preferred,0);
}

/* Only the initial DHCP negotiation counts. Do not tear down a working
 * connection on temporary packet loss or when the WAN is unreachable. */
static int lease_timed_out(unsigned now, int up)
{
    if (up) awaiting_lease=0;
    if (!awaiting_lease || now-lease_start<60000u || !can_rotate()) return 0;
    awaiting_lease=0;
    fallback_next=1;
    return 1;
}

static void fallback_set(int enable)
{
    uint8_t flag=enable?'1':'0';
    fallback_error=!prepare_pan_dirs(pan_paths) ||
        !replace_record(FALLBACK_PATH,pan_paths->fallback_tmp,FALLBACK_BAK,&flag,1);
    if (fallback_error) {
        output("BT fallback: SD error");
        klog("pan","fallback","SD error");
        return;
    }
    fallback_enabled=enable;
    if (!enable) {
        fallback_next=0;
        prefer_next=fallback_active;
    }
    klog("pan","fallback",enable?"on":"off");
}

static int select_bond(const uint8_t *addr)
{
    if (memcmp(nap,addr,6)) {
        gap_drop_link_key_for_bd_addr(nap);
        memcpy(nap,addr,6);
    }
    bond_load();
    if (!bonded) return 0;
    fallback_active=memcmp(nap,preferred,6)!=0;
    auth_failed=0;
    klog("pan","retry",fallback_active?"saved alternative":"primary");
    return 1;
}

static int fallback_prepare(void)
{
    if (!prefer_next && !fallback_next) return 1;
    struct bond *primary=bond_find(preferred,0);
    if (!primary) {
        fallback_next=prefer_next=0;
        return !fallback_active || bonded;
    }
    struct bond *current=bond_find(nap,0);
    struct bond *candidate=fallback_active && current ? current->next : bonds;
    int rotate=fallback_next && fallback_enabled && !prefer_next;
    fallback_next=prefer_next=0;
    if (rotate) {
        for (;candidate;candidate=candidate->next)
            if (candidate!=primary && select_bond(candidate->addr)) return 1;
    }
    if (select_bond(preferred)) return 1;
    prefer_next=1;
    status("bond unavailable");
    return 0;
}
