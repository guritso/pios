#pragma once

/* One read at a time, issued only on the PAN scheduler stack. Keep
 * partial replies private so a sample never mixes two controllers. */
struct radio_read {
    const hci_cmd_t *cmd;
    const char *name;
    unsigned bytes;
};
static const struct radio_read radio_reads[] = {
    {&hci_read_link_supervision_timeout, "slots", 2},
    {&hci_read_rssi, "rssi", 1},
    {&hci_read_link_quality, "quality", 1},
    {&hci_read_failed_contact_counter, "failed", 2},
};
enum { RADIO_N = sizeof radio_reads / sizeof *radio_reads };
static struct {
    unsigned handle, index, rounds, next, issued, sampled;
    int waiting;
    char result[RADIO_N][16], report[120];
} link_sample;

static void radio_begin(unsigned handle)
{
    memset(&link_sample, 0, sizeof link_sample);
    link_sample.handle = handle;
    link_sample.rounds = 1;
    link_sample.next = sys_now();
}

static void radio_advance(void)
{
    link_sample.waiting = 0;
    if (++link_sample.index < RADIO_N) return;
    link_sample.sampled = sys_now();
    unsigned used = 0;
    for (unsigned i = 0; i < RADIO_N; ++i)
        used += snprintf(link_sample.report + used, sizeof link_sample.report - used, "%s%s=%s",
                         i ? " " : "", radio_reads[i].name, link_sample.result[i]);
    klog("bt", "radio", link_sample.report);
    link_sample.index = 0;
    link_sample.rounds--;
    link_sample.next = link_sample.sampled + 5000;
}

static void radio_event(const uint8_t *p)
{
    if (!link_sample.rounds || !link_sample.waiting) return;
    const struct radio_read *r = &radio_reads[link_sample.index];
    if (p[1] < 4) return;
    unsigned op;
    uint8_t status;
    if (p[0] == HCI_EVENT_COMMAND_COMPLETE) {
        op = p[3] | p[4] << 8;
        status = p[5];
    } else if (p[0] == HCI_EVENT_COMMAND_STATUS && p[2]) {
        op = p[4] | p[5] << 8;
        status = p[2];
    } else return;
    if (op != r->cmd->opcode) return;
    char *out = link_sample.result[link_sample.index];
    if (status) snprintf(out, 16, "err%02x", (unsigned)status);
    else {
        if (p[1] != 6 + r->bytes || (unsigned)(p[6] | p[7] << 8) != link_sample.handle)
            return;
        int value = r->bytes == 2 ? p[8] | p[9] << 8 : p[8];
        if (op == HCI_OPCODE_HCI_READ_RSSI) value = (int8_t)value;
        snprintf(out, 16, "%d", value);
    }
    radio_advance();
}

static void radio_poll(void)
{
    if (!link_sample.rounds) return;
    unsigned now = sys_now();
    if (link_sample.waiting) {
        if (now - link_sample.issued >= 2000) {
            strcpy(link_sample.result[link_sample.index], "timeout");
            radio_advance();
        }
        return;
    }
    if ((int32_t)(now - link_sample.next) < 0 || !hci_can_send_command_packet_now()) return;
    link_sample.issued = now;
    link_sample.waiting = 1;
    if (hci_send_cmd(radio_reads[link_sample.index].cmd, link_sample.handle)) {
        link_sample.waiting = 0;
        link_sample.next = now + 100;
    }
}

static void radio_report(char *out)
{
    if (!link_sample.rounds) link_sample.next = sys_now();
    link_sample.rounds = 36;
    if (!*link_sample.report) strcpy(out, "Sampling. Retry bt radio");
    else snprintf(out, MSG, "ACL %u age %u ms\n%s", link_sample.handle,
                  sys_now() - link_sample.sampled, link_sample.report);
}
