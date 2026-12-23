/* Standalone PiOS text editor. Both frontends edit the same byte buffer. */
#define CLI_VERSION "1.2.0"
#include "cli.h"
#include "graphics.h"
#include "pios/bin.h"
#include "pios/input.h"
#include "pios/keys.h"
#include "pios/multitap.h"
#include "../../drivers/video/font.h"
PIOS_PACKAGE_VERSION(CLI_VERSION);

enum { LEFT = 256, RIGHT, UP, DOWN, DELETE_KEY };
static char path[PROC_PATH], name[PROC_PATH];
static int len, pos, exists, changed, prompt, quitting, done;
static int fb = -1, input, width, height, top, left;
static unsigned mode;
static const char *message;

static int write_all(int fd, const char *p, int n)
{
    while (n) {
        int k = sys_write(fd, p, n);
        if (k <= 0) return k ? k : -ENOSPC_;
        n -= k;
        p += k;
    }
    return 0;
}

#include "blocks.h"

/* VFS rename refuses replacement. Keep the old file until the staged
 * write has closed and the second rename has succeeded. */
static const char *save(void)
{
    unsigned n = text_len(name);
    if (!n || n + 5 > sizeof name || name[n-1] == '/') return "Invalid name";
    int replace = exists && str_eq(path, name);
    char tmp[PROC_PATH], bak[PROC_PATH];
    copy_str(tmp, name); copy_str(tmp+n, ".new");
    copy_str(bak, name); copy_str(bak+n, ".bak");
    int fd = sys_open(tmp, O_WRONLY | O_CREAT | O_EXCL);
    if (fd < 0) return "Cannot create .new";
    uint8_t digest[32];
    int rc = stream_text(fd, digest);
    if (sys_close(fd) || rc) { sys_unlink(tmp); return "Write failed"; }
    if (replace) {
        if (!unchanged()) { sys_unlink(tmp); return "File changed on disk"; }
        fd = sys_open(bak, O_RDONLY | O_DIRECTORY);
        if (fd >= 0) { sys_close(fd); sys_unlink(tmp); return ".bak is a directory"; }
        if (sys_move(path, bak, 1)) { sys_unlink(tmp); return "Cannot create .bak"; }
    }
    fd = sys_open(name, O_RDONLY | O_DIRECTORY);
    if (fd >= 0) sys_close(fd);
    if (fd >= 0 || sys_move(tmp, name, 1)) {
        if (replace && sys_move(bak, path, 1)) return "Recover .bak and .new";
        sys_unlink(tmp);
        return "Cannot rename or exists";
    }
    copy_str(path, name);
    for (int i = 0; i < 32; i++) snapshot[i] = digest[i];
    exists = 1;
    changed = 0;
    if (replace && sys_unlink(bak)) return "Saved, .bak retained";
    return "Saved";
}

static int start(int p) { while (p && at(p-1) != '\n') p--; return p; }
static int end(int p) { while (p < len && at(p) != '\n') p++; return p; }

static void edit(int key)
{
    message = 0;
    if (prompt == 2) {
        if (key == 'n' || key == 'N') done = 1;
        if (key == 'y' || key == 'Y') { quitting = 1; key = 15; }
        else { if (key == 7 || key == 24) prompt = 0; return; }
    }
    if (prompt == 1) {
        unsigned n = text_len(name);
        if (key == 7 || key == 24) prompt = quitting = 0;
        else if (key == 127 || key == 8) { if (n) name[n-1] = 0; }
        else if (key == '\n' || key == '\r') {
            message = save();
            if (!changed && exists && str_eq(name, path) && quitting) done = 1;
            prompt = quitting = 0;
        } else if (key >= 32 && key < 127 && n + 1 < sizeof name) {
            name[n] = key; name[n+1] = 0;
        }
        return;
    }
    if (key == 24) { if (changed) prompt = 2; else done = 1; }
    else if (key == 15) { prompt = 1; copy_str(name, path); }
    else if (key == LEFT || key == 2) { if (pos) pos--; }
    else if (key == RIGHT || key == 6) { if (pos < len) pos++; }
    else if (key == 30) pos = 0;
    else if (key == 31) pos = len;
    else if (key == 1) pos = start(pos);
    else if (key == 5) pos = end(pos);
    else if (key == UP || key == DOWN) {
        int a = start(pos), col = pos-a, b = end(pos);
        if (key == UP && !a) return;
        if (key == DOWN && b == len) return;
        a = key == UP ? start(a-1) : b+1;
        b = end(a);
        pos = a+col < b ? a+col : b;
    } else if (key == 127 || key == 8 || key == DELETE_KEY || key == 4) {
        if (key == 127 || key == 8) { if (!pos) return; pos--; }
        if (pos == len) return;
        erase_byte(pos);
    } else if ((key >= 32 && key < 127) || key == 9 || key == 10 || key == 13) {
        if (!insert_byte(key == 13 ? 10 : key)) message = "No space for edit";

    }
}

static void finish(int status) __attribute__((noreturn));
static void finish(int status)
{
    cleanup();
    sys_exit(status);
}

static uint16_t frame[FB_WIDTH*FB_HEIGHT];
static char row[121];
static int x, y;

static void number(int n)
{
    int tens = 0;
    while (n >= 10) { n -= 10; tens++; }
    if (tens) number(tens);
    char c = '0' + n;
    sys_write(1, &c, 1);
}

static void cursor(int r, int c)
{
    put("\033["); number(r+1); put(";"); number(c+1); put("H");
}

static void draw_row(int r, int count)
{
    if (fb < 0) {
        cursor(r, 0);
        put("\033[K");
        if (write_all(1, row, count)) finish(1);
        return;
    }
    for (int col = 0; col < width; col++) {
        int c = col < count ? row[col] : ' ';
        const uint8_t *g = glyphs[(c >= 32 && c <= 126 ? c : '?')-32];
        for (int a = 0, i = 0; a < 12; a++) for (int b = 0; b < 6; b++, i++) {
            unsigned v = (g[i/2] >> (i%2 ? 0 : 4)) & 15;
            if ((r == y && col == x) || !r) v = 15-v;
            frame[(4+r*12+a)*160+2+col*6+b] = v * (r == height-1 ? 0x0861 : 0x1082);
        }
    }
}

static int append(int n, const char *s)
{
    while (*s && n < width) {
        unsigned c = (unsigned char)*s++;
        row[n++] = c >= 32 && c < 127 ? c : '?';
    }
    return n;
}

static void render(void)
{
    if (fb < 0) {
        struct winsize size;
        if (sys_ioctl(1, TIOCGWINSZ, &size)) finish(1);
        width = size.ws_col > 120 ? 120 : size.ws_col;
        height = size.ws_row > 40 ? 40 : size.ws_row;
        if (width < 8 || height < 4) finish(1);
    }
    /* Keep an offset for the first visible line, not a line number.
     * No scan from the beginning of the file on every redraw. */
    if (pos < top) top = start(pos);
    int line = 0, first = start(pos), scan = first;
    while (scan > top && line < height-3) {
        scan = start(scan-1);
        line++;
    }
    top = scan;
    int col = pos-first;
    if (col < left) left = col;
    if (col >= left+width) left = col-width+1;
    x = col-left; y = 1+line;
    int n = append(0, changed ? "nano * " : "nano   ");
    if (fb >= 0) { n = append(n, tap_label(mode)); n = append(n, " "); }
    n = append(n, *path ? path : "[New]");
    draw_row(0,n);
    int p = top;
    for (int r = 1; r < height-1; r++) {
        int b = end(p);
        n = 0;
        for (int j = left < b-p ? p+left : b; j < b && n < width; j++) {
            char c = at(j);
            row[n++] = c == '\t' ? ' ' : c;
        }
        draw_row(r,n);
        p = b < len ? b+1 : len;
    }
    if (prompt == 1) {
        n = append(0,"File: ");
        int off = (int)text_len(name)+n-width+1;
        x = n = append(n,name+(off > 0 ? off : 0)); y = height-1;
    } else if (prompt == 2)
        n = append(0, fb < 0 ? "Save? Y/N  ^G Cancel" : "Save? OK=yes R=no L=back");
    else n = append(0, message ? message : fb < 0 ? "^O Write  ^X Exit" : "L Save  R Exit  # Mode");
    draw_row(height-1,n);
    if (fb < 0) cursor(y,x);
    else if (sys_write(fb,frame,sizeof frame) != sizeof frame) finish(1);
}

static int phone_key(void)
{
    static int last;
    static unsigned when, cycle;
    struct input_event e;
    do {
        if (sys_read(input,&e,sizeof e) != sizeof e) finish(1);
    } while (e.type != INPUT_PRESS && e.type != INPUT_TEXT);
    if(e.type==INPUT_TEXT){last=0;return prompt!=2&&e.key>=32&&e.key<=126?e.key:0;}
    int k = e.key, prev = last;
    last = 0;
    if (prompt == 2) {
        if (k == VITA_OK) return 'y';
        if (k == VITA_SOFT_RIGHT) return 'n';
        if (k == VITA_SOFT_LEFT) return 7;
        return 0;
    }
    if (k == '#') { if (++mode == TAP_MODES) mode = 0; return 0; }
    if (k == VITA_SOFT_LEFT) return prompt ? 7 : 15;
    if (k == VITA_SOFT_RIGHT) return 24;
    if (k == VITA_DIAL) return 0;
    if (k == VITA_OK) return '\n';
    if (k == '*') return 127;
    if (k == VITA_UP || k == VITA_LEFT) return LEFT;
    if (k == VITA_DOWN || k == VITA_RIGHT) return RIGHT;
    if (k >= 0x120 && k <= 0x17e) return k-0x100;
    if (k < '0' || k > '9') return 0;
    if (!message && prev == k && e.ms-when < 700 && mode != TAP_DIGITS) {
        edit(127);
        cycle++;
    } else cycle = 0;
    when = e.ms;
    if (!prompt || text_len(name)+1 < sizeof name) last = k;
    return tap_char(mode,k,&cycle);
}

static int byte(void)
{
    unsigned char c;
    if (sys_read(0,&c,1) != 1) finish(1);
    return c;
}

static int terminal_key(void)
{
    int k = byte();
    if (k != 27) return k;
    int prefix = byte();
    if (prefix != '[' && prefix != 'O') return 0;
    int param = 0;
    do {
        k = byte();
        if (k >= '0' && k <= '9' && param < 100) param = param*10 + k-'0';
    } while (k < 64);
    switch (k) {
    case 'A': return UP;
    case 'B': return DOWN;
    case 'C': return RIGHT;
    case 'D': return LEFT;
    case 'H': return param == 15 ? 30 : 1;
    case 'F': return param == 15 ? 31 : 5;
    case '~': return param == 3 ? DELETE_KEY : 0;
    default: return 0;
    }
}

__attribute__((noreturn)) void _start(int argc, char **argv, char **envp)
{
    env_init(envp);
    if (argc == 2 && cli_info("nano",argv[1],
        "nano [FILE]\nEdit ASCII text in blocks.\n^O Save   ^X Exit   ^G Cancel\nPhone: left Save, right Exit, # Mode",1)) finish(0);
    if (argc > 2 || (argc == 2 && text_len(argv[1])+5 > sizeof path)) {
        err_text("Usage: nano [FILE]"); finish(2);
    }
    if (argc == 2) copy_str(path,argv[1]);
    int rc = load();
    if (rc) {
        if (rc == -EINVAL_) err_text("nano: ASCII text with LF only");
        else if (rc == -E2BIG_) err_text("nano: scratch seek range exceeded");
        else put_err(rc);
        finish(1);
    }
    if (sys_ioctl(0,TIOCGPTY,0) == 1 && sys_ioctl(1,TIOCGPTY,0) == 1) {
        if (sys_ioctl(1,TIOCENTERALT,0) < 0) finish(1);
    } else if (sys_ioctl(0,TIOCGPTY,0) == 0 && sys_ioctl(1,TIOCGPTY,0) == 0) {
        fb = display_open("nano");
        if (fb < 0) finish(1);
        input = sys_open("/dev/input0",O_RDONLY);
        if (input < 0) { put_err(input); finish(1); }
        width = 26; height = 10;
    } else { err_text("nano: terminal required (ssh -t)"); finish(1); }
    int text_route=-1;
    while (!done) {
        if(fb>=0 && text_route!=(prompt!=2)){
            text_route=prompt!=2;
            /* Text is not a response to a yes/no dialog. Older kernels
               ignore the optional routing extension. */
            int r=svc3(SYS_IOCTL,input,INPUTIO_ROUTING,INPUT_ROUTE_HASH|(text_route?INPUT_ROUTE_TEXT:0));
            if(r==-EINVAL_)svc3(SYS_IOCTL,input,INPUTIO_ROUTING,INPUT_ROUTE_HASH);
        }
        render();
        edit(fb < 0 ? terminal_key() : phone_key());
    }
    if (fb < 0) sys_ioctl(1,TIOCLEAVEALT,0);
    finish(0);
}
