#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pios.h"
#define PIOS_INPUT_DRIVER
#include "pios/input.h"
#include "pios/net.h"
#include "pios/storage.h"
#include "pios/keys.h"
#include "pios/multitap.h"
#include "drivers/video/lcd.h"
#include "drivers/input/keypad.h"
#include "drivers/power/power_button.h"
#include "drivers/power/power.h"

static char history[ROWS][COLS + 1], input[LINE];
enum { COMMANDS = 16, SCROLLBACK = 64 };
static char commands[COMMANDS][LINE], draft[LINE];
static unsigned next_cmd, count, depth;
static char past[SCROLLBACK][COLS + 1];
static unsigned next_row, saved_rows, offset, filled;
static int reading, red_pressed, input_overflow;
static char live_ticket[NET_TICKET + 1], live[LINE], snapshot[ROWS][COLS + 1];
static unsigned last_refresh;
enum { OVERLAY_NONE, OVERLAY_TEXT, OVERLAY_TOP };
static int overlay, repeat_ping;
static unsigned view_offset, view_rows;
static char overlay_text[MSG], live_progress[64];
static uint8_t text_start[MSG], text_len[MSG];
static unsigned used, cursor, draft_cursor, last_key, when, edited_at;
static int editing, ctrl, held;
static unsigned tap_mode;
static unsigned pressed_at, repeated_at;
static int cursor_x __attribute__((used));

static void recall(int up)
{
    if (up && depth < count) {
        if (!depth) {
            strcpy(draft, input);
            draft_cursor = cursor;
        }
        ++depth;
    } else if (!up && depth) {
        --depth;
    } else
        return;
    strcpy(input, depth ? commands[(next_cmd + COMMANDS - depth) % COMMANDS] : draft);
    used = strlen(input);
    cursor = depth ? used : draft_cursor;
}

static void remember(void)
{
    if (used && (!count || strcmp(input, commands[(next_cmd + COMMANDS - 1) % COMMANDS]))) {
        strcpy(commands[next_cmd], input);
        next_cmd = (next_cmd + 1) % COMMANDS;
        if (count < COMMANDS)
            ++count;
    }
    depth = 0;
}

static const char *visible_row(unsigned row)
{
    if (row >= offset)
        return history[row - offset];
    return past[(next_row + SCROLLBACK - offset + row) % SCROLLBACK];
}
static int dirty = 1;
static struct power_button button;

void lcd_appinit(void)
{
    sys_data.display.w2 = sys_data.display.w1;
    sys_data.display.h2 = sys_data.display.h1;
}
void keytrn_init(void) { keypad_init(); }
__attribute__((noinline, used)) void brightness(unsigned n) { sys_brightness(n); }

void output(const char *s)
{
    do {
        if (filled < ROWS)
            ++filled;
        else {
            strcpy(past[next_row], history[0]);
            next_row = (next_row + 1) % SCROLLBACK;
            if (saved_rows < SCROLLBACK)
                ++saved_rows;
            if (reading && offset < saved_rows)
                ++offset;
        }
        for (int i = 0; i < ROWS - 1; i++)
            strcpy(history[i], history[i + 1]);
        int k = 0;
        while (*s && *s != '\n' && k < COLS) {
            history[ROWS - 1][k++] = (*s >= 32 && *s <= 126) ? *s : '?';
            s++;
        }
        history[ROWS - 1][k] = 0;
        if (*s == '\n')
            s++;
    } while (*s);
    dirty = 1;
}

#include "drivers/video/fb.h"

static int paused_owner(int pid)
{
    struct proc *p = pid ? proc_by_pid(pid) : NULL;
    return p && p->state == PROC_STOPPED;
}

/* Top half: one-shot ACK, then request the scheduler bottom half. */
__attribute__((noinline, used)) int display_irq(void)
{
    if (platform != VITA_BOARD || !vita_lcdc_ack_irq()) return 0;
    tasks[TASK_LCD].next = uptime_ms;
    return !tasks[TASK_LCD].paused;
}

void refresh(void)
{
    int retired = lcd.state == LCD_ACTIVE;
    int ready = scanout_poll(&lcd, platform == VITA_BOARD && vita_lcdc_supported());
    if (!ready) {
        /* An IRQ advances this deadline. A bounded raw poll still covers
         * completion while IRQs are masked, or a missing interrupt. */
        unsigned retry = lcd.state == LCD_ACTIVE
            ? (vita_lcdc_irq_ready() ? 1u : 4u) : 0u;
        tasks[TASK_LCD].next = uptime_ms + retry;
        return;
    }
    int paused = paused_owner(fb_owner);
    if (retired && ready > 0)
        lcd_retired(paused ? 0 : fb_owner);
    if (ready < 0) {
        lcdc_failed = 1;
        requested_mode = active_mode = DISP_PIO;
        ++lcd_timing.timeouts;
        inflight_owner = 0;
        restore_base();
        previous_valid = 0;
        dirty = 1;
        if (fb_owner) pending_frame = 1;
        /* Recheck bus idle on the next turn before attempting PIO. */
        tasks[TASK_LCD].next = uptime_ms;
        return;
    }
    /* Retire the last transfer before changing buffer ownership or bus mode. */
    if (active_mode != requested_mode) {
        restore_base();
        previous_valid = 0;
        active_mode = requested_mode;
        lcd.state = active_mode >= DISP_LCDC ? LCD_IDLE : LCD_PIO;
        lcd.prime = LCD_PRIME_COMMAND;
        dirty = 1;
        if (fb_owner && !paused) pending_frame = 1;
        tasks[TASK_LCD].next = uptime_ms;
        if (lcd.state == LCD_IDLE) {
            scanout_poll(&lcd, 1);
            return;
        }
    }
    /* A stopped graphics job keeps exclusive descriptors, but tty1 needs
     * the physical screen and keypad back to run fg. */
    static uint16_t *saved;
    static int saved_owner;
    if (saved_owner && (!paused || saved_owner != fb_owner)) {
        if (saved && !pending_frame && saved_owner == fb_owner) {
            base_on_front = 0;
            memcpy(back, saved, FRAME_BYTES);
            pending_frame = 1;
        }
        free(saved);
        saved = NULL;
        saved_owner = 0;
        dirty = 1;
    }
    if (paused && !saved_owner) {
        saved_owner = fb_owner;
        saved = malloc(FRAME_BYTES);
        if (saved) copy_base(saved);
        fb_consume_pending();
        dirty = 1;
    }
    int plane_changed = overlay_tick(app_overlay.pixels && paused_owner(overlay_owner));
    display_stats_tick(paused ? 0 : fb_owner);
    if (fb_owner && !paused) {
        if (pending_frame || plane_changed) {
            frame = !pending_frame && base_on_front ? previous_frame : back;
            present(pending_frame);
            fb_consume_pending();
        }
        return;
    }
    static int previous = -1;
    static int was_visible;
    int accepting = *live && tty_local_reading();
    int visible = (!*live || accepting) && !reading && (uptime_ms - edited_at) % 1000 < 500;
    if (!dirty && previous == online && was_visible == visible) {
        if (plane_changed) {
            frame = base_on_front ? previous_frame : back;
            present(0);
        }
        return;
    }
    was_visible = visible;
    previous = online;
    dirty = 0;
    base_on_front = 0;
    frame = back;
    memset(frame, 0, FRAME_BYTES);
    const int left = (HEIGHT - COLS * CELL_W) / 2;
    const int prompt = WIDTH - CELL_H - 2;
    unsigned skip = used > COLS - 2 ? used - (COLS - 2) : 0;
    if (cursor < skip + 4)
        skip = cursor > 4 ? cursor - 4 : 0;
    cursor_x = -1;
    line_at(left, 2,
            ctrl && !reading          ? "Ctrl 1:Aa ^home vEnd *word"
            : editing && !reading     ? "Edit   ^ left   v right"
            : platform == UNICORN_ARM ? "PiOS   ARM emulated"
            : online                  ? "PiOS   BT connected"
                                      : "PiOS   BT offline",
            0x67fa);
    if (!ctrl && !reading && !editing) line_at(left + 23 * CELL_W, 2, tap_label(tap_mode), 0xffff);
    for (int i = 0; i < ROWS; i++) {
        const char *row = overlay ? snapshot[i] : visible_row(i);
        uint16_t color = 0xffff;
        if (overlay == OVERLAY_TOP) {
            if (!strncmp(row, "top ", 4) || !strncmp(row, "  PID", 5) ||
                !strcmp(row, "SYSTEM TASKS"))
                color = 0x67fa;
            else if (!strncmp(row, "CPU ", 4) || !strncmp(row, "RAM ", 4) || !strncmp(row, "VRAM ", 5) ||
                     !strncmp(row, "Swap ", 5))
                color = 0x4fc0;
        }
        line_at(left, 4 + (i + 1) * CELL_H, row, color);
    }
    if (*live && !accepting) {
        char status[COLS + 1];
        if (ctrl) strcpy(status, "Ctrl + 2: exit");
        else if (overlay && view_rows > ROWS)
            snprintf(status, sizeof status, "^v %u/%u  RED: exit", view_offset + 1, view_rows);
        else strcpy(status, "Ctrl+C or red: exit");
        line_at(left, prompt, status, 0x4fc0);
        present(1);
        return;
    }
    if (reading) {
        line_at(left, prompt, "Scroll  ^ v   OK: back", 0x4fc0);
        present(1);
        return;
    }
    line_at(left, prompt, accepting ? ">" : "$", 0x4fc0);
    line_at(left + 2 * CELL_W, prompt, input + skip, 0x4fc0);
    if (visible) {
        // The right margin leaves two pixels even at the end of a full line.
        cursor_x = left + (2 + cursor - skip) * CELL_W;
        for (int y = prompt + 1; y < prompt + CELL_H - 1; ++y)
            frame[position(cursor_x, y)] = 0x4fc0;
    }
    present(1);
}

static void navigate(int key)
{
    int up = key == VITA_UP;
    last_key = 0;
    if (reading) {
        if (up && offset < saved_rows)
            ++offset;
        else if (key == VITA_DOWN && offset)
            --offset;
    } else if (editing || key == VITA_LEFT || key == VITA_RIGHT) {
        if (up || key == VITA_LEFT) {
            if (cursor)
                --cursor;
        } else if (cursor < used)
            ++cursor;
    } else
        recall(up);
    edited_at = uptime_ms;
    dirty = 1;
}

static void insert(char c)
{
    if (used == LINE - 1) {
        input_overflow = 1;
        return;
    }
    memmove(input + cursor + 1, input + cursor, used - cursor + 1);
    input[cursor++] = c;
    ++used;
}

static void complete(void)
{
    // Only complete at a word boundary. Keep all later arguments intact.
    if (cursor < used && input[cursor] != ' ')
        return;
    char prefix[LINE], choices[MSG];
    memcpy(prefix, input, cursor);
    prefix[cursor] = 0;
    shell_tab(prefix, choices);
    unsigned n = strlen(prefix);
    if (cursor < used && n && prefix[n - 1] == ' ')
        --n;
    if (n + used - cursor < LINE) {
        memmove(input + n, input + cursor, used - cursor + 1);
        memcpy(input, prefix, n);
        used = n + used - cursor;
        cursor = n;
    }
    if (*choices)
        output(choices);
}

static unsigned word_left(unsigned pos)
{
    while (pos && input[pos - 1] == ' ')
        --pos;
    while (pos && input[pos - 1] != ' ')
        --pos;
    return pos;
}

static unsigned word_right(unsigned pos)
{
    while (pos < used && input[pos] != ' ')
        ++pos;
    while (pos < used && input[pos] == ' ')
        ++pos;
    return pos;
}

static void erase_to_cursor(unsigned from)
{
    if (from >= cursor)
        return;
    memmove(input + from, input + cursor, used - cursor + 1);
    used -= cursor - from;
    cursor = from;
}

static void clear_screen(void)
{
    memset(history, 0, sizeof history);
    saved_rows = offset = next_row = filled = 0;
}

static void clear_line(void)
{
    edited_at = uptime_ms;
    used = cursor = last_key = depth = offset = 0;
    input_overflow = 0;
    editing = ctrl = held = 0;
    reading = 0;
    input[0] = 0;
    dirty = 1;
}

static void stop_live(void)
{
    if (*live) {
        if (*live_ticket) {
            char reply[MSG];
            tty_foreground(TTY_LOCAL, live_ticket, 1, reply);
            live_ticket[0] = 0;
        }
        live[0] = 0;
        overlay = repeat_ping = 0;
        view_offset = view_rows = 0;
        output("^C");
    }
    clear_line();
}

static void redraw_overlay(void)
{
    if (overlay == OVERLAY_TOP) {
        view_rows = proc_top_page(&view_offset, &snapshot[0][0], ROWS, sizeof snapshot[0]);
    } else {
        if (view_offset > (view_rows > ROWS ? view_rows - ROWS : 0))
            view_offset = view_rows > ROWS ? view_rows - ROWS : 0;
        memset(snapshot, 0, sizeof snapshot);
        for (unsigned i = 0; i < ROWS && view_offset + i < view_rows; ++i) {
            unsigned idx = view_offset + i;
            memcpy(snapshot[i], overlay_text + text_start[idx], text_len[idx]);
        }
    }
    dirty = 1;
}

static void show_overlay(const char *text)
{
    snprintf(overlay_text, sizeof overlay_text, "%s", text);
    view_rows = 0;
    for (unsigned i = 0; overlay_text[i];) {
        unsigned start = i;
        while (overlay_text[i] && overlay_text[i] != '\n' && i - start < COLS) ++i;
        text_start[view_rows] = (uint8_t)start;
        text_len[view_rows++] = (uint8_t)(i - start);
        if (overlay_text[i] == '\n') ++i;
    }
    overlay = OVERLAY_TEXT;
    redraw_overlay();
}

static void scroll_overlay(int up)
{
    if (up && view_offset) --view_offset;
    else if (!up && view_offset + ROWS < view_rows) ++view_offset;
    else return;
    redraw_overlay();
}

static void start_top(void)
{
    strcpy(live, "top");
    overlay = OVERLAY_TOP;
    view_offset = 0;
    last_refresh = uptime_ms;
    proc_top_sample(1);
    redraw_overlay();
}

static void live_tick(void)
{
    if (!*live) return;
    if (overlay == OVERLAY_TOP) {
        if (uptime_ms - last_refresh >= 1000) {
            last_refresh = uptime_ms;
            proc_top_sample(0);
            redraw_overlay();
        }
        return;
    }
    char reply[MSG];
    if (*live_ticket) {
        tty_foreground(TTY_LOCAL, live_ticket, 0, reply);
        if (!strncmp(reply, TTY_JOB_BYTES, sizeof TTY_JOB_BYTES - 1)) {
            const char *s = reply + sizeof TTY_JOB_BYTES - 1;
            char *dst = reply;
            while (*s && s[1]) {
                unsigned c = (s[0] <= '9' ? s[0] - '0' : s[0] - 'a' + 10) * 16 +
                             (s[1] <= '9' ? s[1] - '0' : s[1] - 'a' + 10);
                *dst++ = c ? (char)c : '?';
                s += 2;
            }
            *dst = 0;
            output(reply);
            return;
        }
        if (!strncmp(reply, TTY_JOB_LOG, sizeof TTY_JOB_LOG - 1)) {
            if (reply[sizeof TTY_JOB_LOG - 1]) output(reply + sizeof TTY_JOB_LOG - 1);
            return;
        }
        if (!strcmp(reply, TTY_JOB_PENDING))
            return;
        if (!strncmp(reply, TTY_JOB_PROGRESS, sizeof TTY_JOB_PROGRESS - 1)) {
            const char *status = reply + sizeof TTY_JOB_PROGRESS - 1;
            if (!overlay || strcmp(status, live_progress)) {
                strncpy(live_progress, status, sizeof live_progress - 1);
                live_progress[sizeof live_progress - 1] = 0;
                overlay = 1;
                show_overlay(live_progress);
            }
            return;
        }
        overlay = 0;
        live_progress[0] = 0;
        live_ticket[0] = 0;
        const unsigned prefix = sizeof TTY_JOB_DONE - 1;
        const char *result = !strncmp(reply, TTY_JOB_DONE, prefix) ? reply + prefix : reply;
        if ((!strcmp(live, "top") && !strncmp(result, "top ", 4)) ||
            ((!strcmp(live, "df") || !strcmp(live, "df -h")) && !strncmp(result, "SD scan ", 8))) {
            overlay = 1;
            show_overlay(result);
            return;
        }
        output(result);
        if (!repeat_ping) {
            live[0] = 0;
            dirty = 1;
            return;
        }
    }
    if (uptime_ms - last_refresh < 1000) return;
    last_refresh = uptime_ms;
    shell_submit(TTY_LOCAL, live, reply);
    if ((!strcmp(live, "top") && !strncmp(reply, "top ", 4)) ||
        ((!strcmp(live, "df") || !strcmp(live, "df -h")) && !strncmp(reply, "SD scan ", 8))) {
        overlay = 1;
        show_overlay(reply);
    }
    else if (!strncmp(reply, TTY_JOB_PREFIX, sizeof TTY_JOB_PREFIX - 1))
        strcpy(live_ticket, reply + sizeof TTY_JOB_PREFIX - 1);
    else {
        live[0] = 0;
        overlay = repeat_ping = 0;
        output(reply);
        dirty = 1;
    }
}

static int ctrl_code(int k)
{
    if (k >= 0x101 && k <= 0x11f)
        return k;
    if (!ctrl)
        return 0;
    switch (k) {
    case VITA_UP:
    case 0x161:
        return 0x101;
    case VITA_DOWN:
    case 0x165:
        return 0x105;
    case '4':
        return 0x11c;
    case '6':
        return 0x11d;
    case '*':
    case VITA_SOFT_RIGHT:
    case 0x177:
        return 0x117;
    case '#':
    case 0x175:
        return 0x115;
    case '0':
    case VITA_SOFT_LEFT:
    case 0x16c:
        return 0x10c;
    case '9': return 0x11a;
    case '2':
    case 0x163:
        return 0x103;
    case 0x16b:
        return 0x10b;
    default:
        return -1;
    }
}

static void apply_ctrl(int code)
{
    ctrl = 0;
    last_key = 0;
    edited_at = uptime_ms;
    dirty = 1;
    switch (code) {
    case 0x101:
        cursor = 0;
        break;
    case 0x103:
        stop_live();
        break;
    case 0x105:
        cursor = used;
        break;
    case 0x10b:
        used = cursor;
        input[used] = 0;
        break;
    case 0x10c:
        clear_screen();
        break;
    case 0x115:
        if (input_overflow) clear_line();
        else erase_to_cursor(0);
        break;
    case 0x117:
        erase_to_cursor(word_left(cursor));
        break;
    case 0x11c:
        cursor = word_left(cursor);
        break;
    case 0x11d:
        cursor = word_right(cursor);
        break;
    }
}

void keyboard(void)
{
    static unsigned pos;
    int k = 0;
    int active_input = paused_owner(input_owner) ? 0 : input_owner;
    if (active_input) input_tick();
    int red = red_down() != 0;
    enum power_action action = power_sample(&button, uptime_ms, red, copy_busy());
    if (action == POWER_OFF)
        shutdown_pending = 1;
    if (red_pressed && !red && action == IDLE) {
        if (active_input || (fb_owner && !paused_owner(fb_owner)))
            proc_interrupt_group(active_input ? active_input : fb_owner);
        else stop_live();
    }
    red_pressed = red;
    char background[MSG];
    tty_drain(TTY_LOCAL, background, 0);
    if (*background) output(background);
    int event = sys_event(&k);
    if (event == EVENT_KEYDOWN && ctrl_code(k) == 0x11a && (active_input || *live_ticket)) {
        ctrl = 0;
        if (active_input) proc_suspend_group(active_input);
        else {
            char result[MSG];
            tty_foreground(TTY_LOCAL, live_ticket, 2, result);
            if (!strncmp(result, TTY_JOB_DONE, sizeof TTY_JOB_DONE - 1))
                output(result + sizeof TTY_JOB_DONE - 1);
        }
        return;
    }
    if (active_input) {
        if (event == EVENT_KEYDOWN && k == VITA_DIAL) {
            held = k;
            pressed_at = uptime_ms;
        }
        if (event == EVENT_KEYUP && k == VITA_DIAL && held == k) {
            ctrl = uptime_ms - pressed_at >= 600;
            held = 0;
        }
        if (event == EVENT_KEYDOWN && (k == 0x103 || (ctrl && ctrl_code(k) == 0x103))) {
            ctrl = 0;
            proc_interrupt_group(input_owner);
        } else if (event == EVENT_KEYDOWN || event == EVENT_KEYUP) {
            if (event == EVENT_KEYDOWN) ctrl = 0;
            input_key(k, event == EVENT_KEYDOWN);
        }
        if (*live) live_tick();
        return;
    }
    int accepting = *live ? tty_local_reading() : 0;
    if (accepting == 2 && event == EVENT_KEYDOWN && k != VITA_DIAL) {
        int c = k == VITA_OK || k == '#' ? '\n' : k == '*' ? 127 :
                k >= 0x100 && k < 0x180 ? k - 0x100 : k;
        if (c > 0 && c < 128) tty_local_input("", c);
        live_tick();
        return;
    }
    if (*live) {
        if (accepting && event == EVENT_KEYDOWN && (k == 0x104 || (ctrl && k == '3'))) {
            tty_local_input(input, 4);
            clear_line();
            return;
        }
        if (event == EVENT_KEYDOWN && (k == 0x103 || (ctrl && ctrl_code(k) == 0x103))) {
            stop_live();
            return;
        }
        if (overlay && !ctrl && (k == VITA_UP || k == VITA_DOWN)) {
            if (event == EVENT_KEYDOWN) {
                held = k;
                pressed_at = repeated_at = uptime_ms;
                scroll_overlay(k == VITA_UP);
                return;
            }
            if (event == EVENT_KEYUP && held == k) held = 0;
        }
        if (overlay && (held == VITA_UP || held == VITA_DOWN) &&
            uptime_ms - pressed_at >= 400 && uptime_ms - repeated_at >= 90) {
            repeated_at = uptime_ms;
            scroll_overlay(held == VITA_UP);
        }
        if (!accepting && k != VITA_DIAL) event = EVENT_END;
        live_tick();
        if (held == VITA_UP || held == VITA_DOWN) return;
    }
    if ((held == VITA_OK || held == VITA_DIAL) && uptime_ms - pressed_at >= 600) {
        if (held == VITA_OK)
            editing = !editing;
        else
            ctrl = !ctrl;
        held = 0;
        edited_at = uptime_ms;
        dirty = 1;
    }
    if (event == EVENT_KEYUP) {
        if (k != held)
            return;
        held = 0;
        if (k != VITA_OK && k != VITA_DIAL)
            return;
    } else if (event == EVENT_KEYDOWN) {
        held = 0;
        if ((k == VITA_OK || k == VITA_DIAL) && !reading) {
            last_key = 0;
            held = k;
            pressed_at = uptime_ms;
            return;
        }
        if ((k == VITA_UP || k == VITA_DOWN) && !ctrl) {
            held = k;
            pressed_at = repeated_at = uptime_ms;
        }
    } else {
        if (held && held != VITA_OK && held != VITA_DIAL && uptime_ms - pressed_at >= 400 &&
            uptime_ms - repeated_at >= 90) {
            repeated_at = uptime_ms;
            navigate(held);
        }
        return;
    }
    edited_at = uptime_ms;
    if (*live && !accepting)
        return;
    if (ctrl) {
        if (k == '1') tap_mode = (tap_mode + 1) % TAP_MODES;
        apply_ctrl(ctrl_code(k));
        return;
    }
    if (k == VITA_SOFT_LEFT || (reading && (k == VITA_SOFT_RIGHT || k == VITA_OK))) {
        reading = !reading;
        offset = last_key = 0;
        dirty = 1;
        return;
    }
    if (k == VITA_UP || k == VITA_DOWN || k == VITA_LEFT || k == VITA_RIGHT) {
        navigate(k);
        return;
    }
    if (reading)
        return;
    if (k >= 0x101 && k <= 0x11f) {
        apply_ctrl(ctrl_code(k));
        return;
    }
    // The emulator's full keyboard supplies literal ASCII above the matrix range.
    if (k >= 0x120 && k <= 0x17e) {
        last_key = 0;
        insert(k - 0x100);
    } else if (k >= '0' && k <= '9') {
        if (tap_mode != TAP_DIGITS && cursor && last_key == (unsigned)k && uptime_ms - when < 700) {
            ++pos;
            input[cursor - 1] = tap_char(tap_mode, k, &pos);
        } else {
            pos = 0;
            insert(tap_char(tap_mode, k, &pos));
        }
        when = uptime_ms;
        last_key = k;
    } else {
        last_key = 0;
        if (k == VITA_DIAL) {
            complete();
        } else if (k == '*' || k == VITA_SOFT_RIGHT) {
            if (cursor)
                erase_to_cursor(cursor - 1);
        } else if (k == '#' || k == VITA_OK) {
            if (input_overflow) {
                output("E2BIG: input not sent");
                clear_line();
                return;
            }
            if (accepting) {
                tty_local_input(input, '\n');
                clear_line();
                return;
            }
            char reply[MSG];
            if (!used)
                return;
            remember();
            output(input);
            if (!strcmp(input, "top")) {
                start_top();
                editing = 0;
                cursor = used = 0;
                input[0] = 0;
                return;
            }
            view_offset = view_rows = 0;
            shell_submit(TTY_LOCAL, input, reply);
            if ((!strcmp(input, "top") && !strncmp(reply, "top ", 4)) ||
                ((!strcmp(input, "df") || !strcmp(input,"df -h")) && !strncmp(reply,"SD scan ",8))) {
                strcpy(live, input);
                last_refresh = uptime_ms;
                overlay = 1;
                show_overlay(reply);
            } else if (!strncmp(reply, TTY_JOB_PREFIX, sizeof TTY_JOB_PREFIX - 1)) {
                repeat_ping = !strcmp(input, "ping") || !strncmp(input, "ping ", 5);
                strcpy(live_ticket, reply + sizeof TTY_JOB_PREFIX - 1);
                strcpy(live, input);
                last_refresh = uptime_ms;
            } else if (!strcmp(reply, CLEAR_SCREEN))
                clear_screen();
            else
                output(reply);
            editing = 0;
            cursor = used = 0;
        }
    }
    input[used] = 0;
    dirty = 1;
}
void board_off(void) { power_off(); }
