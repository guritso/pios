#pragma once
#include <stdint.h>
#include <string.h>
#include "net/bluetooth/bt_menu.h"

/* BR/EDR Inquiry. Lap GIAC, 6 * 1.28 s, no response-count limit in
 * the controller. Our display/cache are bounded independently. */
enum { HCI_INQUIRY_OP = 0x0401, HCI_INQUIRY_CANCEL_OP = 0x0402,
       BT_INQUIRY_MS = 10000, BT_CANCEL_MS = 3000 };
enum inquiry_phase { INQ_IDLE, INQ_SEND, INQ_RUNNING, INQ_CANCEL_SEND,
                     INQ_CANCEL_WAIT, INQ_WAIT_END, INQ_UNCERTAIN };
enum inquiry_tx { INQ_NO_TX, INQ_START_TX, INQ_CANCEL_TX };

struct inquiry {
    uint32_t since, revision;
    enum inquiry_phase phase;
    enum bt_busca_state result, cancel_result;
    uint8_t count, capped, error, ended, running_ack, credits;
    struct {
        uint8_t address[6], name_kind;
        char name[BT_VIS_NAME];
    } peer[BT_VIS_MAX];
};

static inline void inquiry_finish(struct inquiry *s, enum bt_busca_state result,
                                   unsigned error)
{
    s->phase = result == BT_BUSCA_UNKNOWN ? INQ_UNCERTAIN : INQ_IDLE;
    s->result = result;
    s->error = error;
    for (unsigned i = 0; i < s->count; ++i)
        memset(s->peer[i].address, 0, sizeof(s->peer[i].address));
    ++s->revision;
}

static inline void inquiry_start(struct inquiry *s, uint32_t now)
{
    uint32_t revision = s->revision + 1;
    memset(s, 0, sizeof(*s));
    s->revision = revision;
    s->since = now;
    s->phase = INQ_SEND;
    s->result = BT_BUSCA_RUNNING;
    s->credits = 1;
}

static inline int inquiry_active(const struct inquiry *s)
{
    return s->phase != INQ_IDLE && s->phase != INQ_UNCERTAIN;
}

static void inquiry_cancel(struct inquiry *s, uint32_t now, enum bt_busca_state why)
{
    if (s->phase == INQ_SEND) {
        inquiry_finish(s, why, 0); /* Nothing was sent. */
    } else if (s->phase == INQ_RUNNING) {
        s->cancel_result = why;
        s->result = BT_BUSCA_STOPPING;
        s->phase = INQ_CANCEL_SEND;
        s->since = now;
        ++s->revision;
    }
}

static enum inquiry_tx inquiry_tick(struct inquiry *s, uint32_t now, int may_send)
{
    uint32_t age = now - s->since;
    if (s->phase == INQ_RUNNING && age >= BT_INQUIRY_MS) {
        inquiry_cancel(s, now, BT_BUSCA_TIMEOUT);
        age = 0;
    }
    if ((s->phase == INQ_CANCEL_SEND || s->phase == INQ_CANCEL_WAIT ||
         s->phase == INQ_WAIT_END) && age >= BT_CANCEL_MS) {
        inquiry_finish(s, BT_BUSCA_UNKNOWN, 0);
        return INQ_NO_TX;
    }
    if (s->phase == INQ_SEND && age >= BT_CANCEL_MS) {
        inquiry_finish(s, BT_BUSCA_TIMEOUT, 0);
        return INQ_NO_TX;
    }
    if (!may_send)
        return INQ_NO_TX;
    if (s->phase == INQ_SEND) {
        s->phase = INQ_RUNNING;
        s->since = now;
        s->credits = 0;
        return INQ_START_TX;
    }
    if (s->phase == INQ_CANCEL_SEND && s->running_ack && s->credits) {
        s->phase = INQ_CANCEL_WAIT;
        s->since = now;
        s->credits = 0;
        return INQ_CANCEL_TX;
    }
    return INQ_NO_TX;
}

static void inquiry_name(struct inquiry *s, unsigned index, const uint8_t *data, unsigned n)
{
    for (unsigned i = 0; i < n && data[i];) {
        unsigned k = data[i++];
        if (k > n - i)
            return;
        unsigned type = data[i];
        unsigned priority = type == 9 ? 2 : type == 8 ? 1 : 0;
        if (priority > s->peer[index].name_kind && k > 1) {
            unsigned copied = 0;
            for (; copied < k - 1 && copied < BT_VIS_NAME - 1 && data[i + 1 + copied]; ++copied) {
                unsigned b = data[i + 1 + copied];
                s->peer[index].name[copied] = b >= 0x20 && b <= 0x7e ? b : '?';
            }
            s->peer[index].name[copied] = 0;
            if (copied) {
                s->peer[index].name_kind = priority;
                ++s->revision;
            }
        }
        i += k;
    }
}

static void inquiry_observe(struct inquiry *s, const uint8_t *record, int extended)
{
    unsigned i = 0;
    for (; i < s->count; ++i)
        if (!memcmp(s->peer[i].address, record, 6))
            break;
    if (i == s->count) {
        if (i == BT_VIS_MAX) {
            if (!s->capped) {
                s->capped = 1;
                ++s->revision;
            }
            return;
        }
        memcpy(s->peer[i].address, record, 6);
        ++s->count;
        ++s->revision;
    }
    if (extended)
        inquiry_name(s, i, record + 14, 240);
}

static void inquiry_event(struct inquiry *s, const uint8_t *p)
{
    if (!inquiry_active(s) || s->phase == INQ_SEND)
        return;
    unsigned code = p[1], n = p[2];
    const uint8_t *d = p + 3;
    if (code == 0x0f && n == 4)
        s->credits = d[1];
    else if (code == 0x0e && n >= 3)
        s->credits = d[0];
    if (code == 0x0f && n == 4 && d[2] == 1 && d[3] == 4) {
        if (!d[0]) {
            s->running_ack = 1;
            return;
        }
        /* A rejected entry does not grant ownership of a possible
         * already-running inquiry (0x0c Command Disallowed). */
        if (d[0] == 0x0c) {
            inquiry_finish(s, BT_BUSCA_UNKNOWN, d[0]);
        } else if (s->phase == INQ_CANCEL_WAIT) {
            s->ended = 1; /* Still drain the Cancel completion. */
        } else {
            inquiry_finish(s, s->phase == INQ_RUNNING ? BT_BUSCA_REJECTED :
                           s->cancel_result, d[0]);
        }
        return;
    }
    if (code == 0x01 && n == 1) {
        if (s->phase == INQ_CANCEL_WAIT) {
            s->ended = 1; /* Don't reuse the mailbox before the command reply. */
        } else if (s->phase == INQ_RUNNING) {
            inquiry_finish(s, d[0] ? BT_BUSCA_REJECTED : BT_BUSCA_DONE, d[0]);
        } else {
            inquiry_finish(s, s->cancel_result, 0);
        }
        return;
    }
    if (s->phase == INQ_CANCEL_WAIT && code == 0x0e && n == 4 &&
        d[1] == 2 && d[2] == 4) {
        if (!d[3] || s->ended) {
            inquiry_finish(s, s->cancel_result, 0);
        } else {
            /* Cancel was refused; only Inquiry Complete now proves idle. */
            s->phase = INQ_WAIT_END;
            s->error = d[3];
        }
        return;
    }
    if (s->phase != INQ_RUNNING || n <= 1)
        return;
    unsigned count = d[0], stride;
    if (!count)
        return;
    if (code == 0x2f && n == 255 && count == 1)
        stride = 254;
    else if ((code == 0x02 || code == 0x22) && n == 1 + count * 14)
        stride = 14;
    else if (code == 0x22 && n == 1 + count * 15)
        stride = 15;
    else
        return;
    for (unsigned i = 0; i < count; ++i)
        inquiry_observe(s, d + 1 + i * stride, stride == 254);
}
