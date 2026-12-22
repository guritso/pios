#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define MSG 208
#define HCI_EVENT_COMMAND_COMPLETE 14
#define HCI_EVENT_COMMAND_STATUS 15
#define HCI_OPCODE_HCI_READ_RSSI 0x1405
typedef struct { unsigned opcode; } hci_cmd_t;
static const hci_cmd_t hci_read_rssi = {0x1405}, hci_read_link_quality = {0x1403},
    hci_read_link_supervision_timeout = {0xc36}, hci_read_failed_contact_counter = {0x1401};
static unsigned now, op, calls, samples;
static int ready;
static unsigned sys_now(void) { return now; }
static int hci_can_send_command_packet_now(void) { return ready; }
static int hci_send_cmd(const hci_cmd_t *cmd, unsigned handle)
{
    assert(handle == 50);
    op = cmd->opcode;
    calls++;
    return 0;
}
static void klog(const char *src, const char *tag, const char *sample)
{
    assert(!strcmp(src, "bt") && !strcmp(tag, "radio") && *sample);
    samples++;
}
#include "radio.h"

int main(void)
{
    now = UINT32_MAX - 10;
    radio_begin(50);
    radio_poll();
    assert(!calls);
    ready = 1;
    radio_poll();
    assert(op == 0xc36);
    uint8_t event[] = {14,8,1,0x36,0xc,0,51,0,0,32};
    radio_event(event);
    assert(link_sample.waiting);
    event[6] = 50;
    radio_event(event);
    radio_poll();
    assert(op == 0x1405);
    radio_event((uint8_t[]){14,7,1,5,20,0,50,0,249});
    radio_poll();
    assert(op == 0x1403);
    radio_event((uint8_t[]){14,7,1,3,20,0,50,0,210});
    radio_poll();
    assert(op == 0x1401);
    radio_event((uint8_t[]){14,8,1,1,20,0,50,0,0x34,0x12});
    assert(samples == 1 && !strcmp(link_sample.report,"slots=8192 rssi=-7 quality=210 failed=4660"));
    char out[MSG];
    radio_report(out);
    assert(strstr(out, "ACL 50 age 0 ms"));
    radio_poll();
    radio_event((uint8_t[]){15,4,1,1,0x36,12});
    radio_poll();
    now += 2001;
    radio_poll();
    assert(!strcmp(link_sample.result[0],"err01") && !strcmp(link_sample.result[1],"timeout"));
    radio_begin(37);
    assert(!*link_sample.report && !link_sample.waiting);
    puts("Radio diagnostics passed");
}
