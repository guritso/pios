#include <string.h>
#include "pios.h"
#include "pios/storage.h"
#include "pios/keys.h"
#include "drivers/video/lcd.h"
#include "drivers/input/keypad.h"
#include "drivers/power/power_button.h"
#include "drivers/power/power.h"

static uint16_t pixels[WIDTH * HEIGHT] __attribute__((aligned(32)));
static char history[ROWS][COLS + 1], input[LINE];
enum { COMMANDS = 16, SCROLLBACK = 64 };
static char commands[COMMANDS][LINE], draft[LINE];
static unsigned next_cmd, count, depth;
static char past[SCROLLBACK][COLS + 1];
static unsigned next_row, saved_rows, offset, filled;
static int reading, red_pressed;
static char live[LINE], snapshot[ROWS][COLS + 1];
static unsigned last_refresh;
static int overlay;
static unsigned used, cursor, draft_cursor, last_key, when, edited_at;
static int editing, ctrl, held;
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

void refresh(void)
{
    static int previous = -1;
    static int was_visible;
    int visible = !*live && !reading && (uptime_ms - edited_at) % 1000 < 500;
    if (!dirty && previous == online && was_visible == visible)
        return;
    was_visible = visible;
    previous = online;
    dirty = 0;
    frame = pixels;
    memset(frame, 0, FRAME_BYTES);
    const int left = (HEIGHT - COLS * CELL_W) / 2;
    const int prompt = WIDTH - CELL_H - 2;
    unsigned skip = used > COLS - 2 ? used - (COLS - 2) : 0;
    if (cursor < skip + 4)
        skip = cursor > 4 ? cursor - 4 : 0;
    cursor_x = -1;
    line_at(left, 2,
            ctrl && !reading          ? "Ctrl ^home vend *word 0clr"
            : editing && !reading     ? "Edit   ^ left   v right"
            : platform == UNICORN_ARM ? "PiOS   ARM emulated"
            : online                  ? "PiOS   BT connected"
                                      : "PiOS   BT offline",
            0x67fa);
    for (int i = 0; i < ROWS; i++)
        line_at(left, 4 + (i + 1) * CELL_H, overlay ? snapshot[i] : visible_row(i), 0xffff);
    if (*live) {
        line_at(left, prompt, ctrl ? "Ctrl + 2: exit" : "Ctrl+C or red: exit", 0x4fc0);
        present();
        return;
    }
    if (reading) {
        line_at(left, prompt, "Scroll  ^ v   OK: back", 0x4fc0);
        present();
        return;
    }
    line_at(left, prompt, "$", 0x4fc0);
    line_at(left + 2 * CELL_W, prompt, input + skip, 0x4fc0);
    if (visible) {
        // The right margin leaves two pixels even at the end of a full line.
        cursor_x = left + (2 + cursor - skip) * CELL_W;
        for (int y = prompt + 1; y < prompt + CELL_H - 1; ++y)
            frame[position(cursor_x, y)] = 0x4fc0;
    }
    present();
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
    if (used == LINE - 1)
        return;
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
    editing = ctrl = held = 0;
    reading = 0;
    input[0] = 0;
    dirty = 1;
}

static void stop_live(void)
{
    if (*live) {
        if (!overlay && fetch_owner == TTY_LOCAL && !strncmp(fetch, "ping:", 5))
            mute_local_ping = 1;
        live[0] = 0;
        overlay = 0;
        output("^C");
    }
    clear_line();
}

static void show_overlay(const char *text)
{
    memset(snapshot, 0, sizeof snapshot);
    for (int i = 0; *text && i < ROWS; ++i) {
        int col = 0;
        while (*text && *text != '\n' && col < COLS)
            snapshot[i][col++] = *text++;
        if (*text == '\n')
            ++text;
    }
    dirty = 1;
}

static void live_tick(void)
{
    if (!*live || uptime_ms - last_refresh < 1000)
        return;
    // One shared network request may be in flight. Let it finish before retrying.
    if (!overlay && *fetch)
        return;
    char reply[MSG];
    last_refresh = uptime_ms;
    shell_submit(TTY_LOCAL, live, reply);
    if (overlay && live[0]=='d' && strncmp(reply, "SD scan ", 8)) {
        live[0] = 0;
        overlay = 0;
        output(reply);
    } else if (overlay && (!strncmp(reply, "top ", 4) || !strncmp(reply, "SD scan ", 8)))
        show_overlay(reply);
    else if (strcmp(reply, "queued: ping status")) {
        stop_live();
        output(reply);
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
        erase_to_cursor(0);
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
    static const char *const map[] = {" 0",   "./-1", "abc2",  "def3", "ghi4",
                                      "jkl5", "mno6", "pqrs7", "tuv8", "wxyz9"};
    static unsigned pos;
    int k = 0;
    int red = red_down() != 0;
    enum power_action action = power_sample(&button, uptime_ms, red, copy_busy());
    if (action == POWER_OFF)
        shutdown_pending = 1;
    if (red_pressed && !red && action == IDLE)
        stop_live();
    red_pressed = red;
    int event = sys_event(&k);
    if (*live) {
        if (event == EVENT_KEYDOWN && (k == 0x103 || (ctrl && ctrl_code(k) == 0x103))) {
            stop_live();
            return;
        }
        if (k != VITA_DIAL)
            event = EVENT_END;
        live_tick();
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
    if (*live)
        return;
    if (ctrl) {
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
        const char *set = map[k - '0'];
        if (cursor && last_key == (unsigned)k && uptime_ms - when < 700) {
            if (!set[++pos])
                pos = 0;
            input[cursor - 1] = set[pos];
        } else {
            if (used == LINE - 1)
                return;
            pos = 0;
            insert(set[pos]);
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
            char reply[MSG];
            if (!used)
                return;
            remember();
            output(input);
            shell_submit(TTY_LOCAL, input, reply);
            if ((!strcmp(input, "top") && !strncmp(reply, "top ", 4)) ||
                ((!strcmp(input, "df") || !strcmp(input,"df -h")) && !strncmp(reply,"SD scan ",8))) {
                strcpy(live, input);
                last_refresh = uptime_ms;
                overlay = 1;
                show_overlay(reply);
            } else if ((!strcmp(input, "ping") || !strncmp(input, "ping ", 5)) &&
                       !strcmp(reply, "queued: ping status")) {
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
