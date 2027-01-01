/* The ARM shell owns its line editor. Children inherit the saved tty mode. */
#include "pios/keymap.h"
enum { HIST = 16, HIST_BYTES = HIST * LINE_CAP };
static char history[HIST_BYTES];
static uint16_t history_len[HIST];
static unsigned history_count, history_bytes;

static void remember_line(unsigned len)
{
    unsigned drop = 0, oldest = 0;
    if (history_count && str_eq(line, history + history_bytes - history_len[history_count - 1]))
        return;
    while (history_count - oldest >= HIST || history_bytes - drop + len > HIST_BYTES)
        drop += history_len[oldest++];
    if (oldest) {
        history_bytes -= drop;
        history_count -= oldest;
        for (unsigned i = 0; i < history_bytes; i++) history[i] = history[i + drop];
        for (unsigned i = 0; i < history_count; i++) history_len[i] = history_len[i + oldest];
    }
    copy_str(history + history_bytes, line);
    history_len[history_count++] = len;
    history_bytes += len;
}

static const char *history_at(unsigned depth)
{
    unsigned offset = history_bytes;
    for (unsigned i = history_count; depth--;)
        offset -= history_len[--i];
    return history + offset;
}

#include "sh_history.h"

static void move_cursor(unsigned n, char dir)
{
    if (!n) return;
    put("\033[");
    put_uint(n);
    sys_write(1, &dir, 1);
}

static void complete_word(unsigned *used)
{
    unsigned first = *used, base;
    while (first && line[first - 1] != ' ' && line[first - 1] != '|') first--;
    base = first;
    for (unsigned i = first; i < *used; ++i)
        if (line[i] == '/') base = i + 1;
    char dir[SHELL_LINE_CAP], name[PROC_PATH], match[PROC_PATH];
    unsigned n = base - first;
    for (unsigned i = 0; i < n; i++) dir[i] = line[first+i];
    dir[n] = 0;
    int fd = sys_open(n ? dir : first ? "." : "/bin", O_RDONLY | O_DIRECTORY);
    if (fd < 0) return;
    int kind, last = 0;
    unsigned matches = 0, common = 0, prefix = *used - base;
    while ((kind = sys_getdents(fd, name, sizeof name)) > 0) {
        unsigned i = 0;
        while (i < prefix && name[i] && line[base+i] == name[i]) ++i;
        if (i != prefix) continue;
        if (!matches++) {
            copy_str(match, name);
            common = text_len(name);
            last = kind;
        } else {
            while (i < common && name[i] == match[i]) ++i;
            common = i;
        }
    }
    sys_close(fd);
    if (!matches || base + common + 1 >= SHELL_LINE_CAP) return;
    for (unsigned i = prefix; i < common; ++i) line[(*used)++] = match[i];
    if (matches == 1) line[(*used)++] = last == 2 ? '/' : ' ';
    line[*used] = 0;
}

static int read_command(char *buf)
{
    return svc3(SYS_READCMD, 0, (uintptr_t)buf, 1);
}

/* One formatter for the handset and SSH. It abbreviates the current HOME
 * only on a path boundary and sends no escape bytes to the local keypad. */
static void get_prompt(struct local_prompt *prompt)
{
    char *cwd = prompt->directory;
    if (sys_getcwd(cwd, sizeof prompt->directory) < 0) copy_str(cwd, "?");
    const char *home = getenv("HOME");
    if (home && *home) {
        unsigned n = text_len(home);
        while (n > 1 && home[n - 1] == '/') --n;
        unsigned i = 0;
        while (i < n && home[i] == cwd[i]) ++i;
        if (i == n && (!cwd[i] || cwd[i] == '/')) {
            /* Source is at or after the destination; copy forward. */
            copy_str(cwd + 1, cwd + n);
            cwd[0] = '~';
        }
    }
    const char *style = getenv("PROMPT_STATUS_COLOR");
    prompt->error_marker = command_status != 0 && style && str_eq(style, "1");
}

static void write_prompt(void)
{
    struct local_prompt prompt;
    get_prompt(&prompt);
    put(prompt.directory);
    put(prompt.error_marker ? " \033[31m$\033[0m " : " $ ");
}

static int edit_command(void)
{
    struct termios saved;
    char draft[SHELL_LINE_CAP];
    unsigned used = 0, pos = 0, depth = 0, esc = 0, esc_arg=0, esc_mod=0, esc_second=0;
    int overflow = 0;
    if (tcgetattr(0, &saved)) return -1;
    struct termios edit = saved;
    int editing = (saved.c_lflag & (ICANON | ECHO)) == (ICANON | ECHO);
    if (editing) {
        edit.c_lflag &= ~(ICANON | ECHO);
        edit.c_cc[VMIN] = 1;
        if (tcsetattr(0, TCSETS, &edit)) return -1;
    }
    write_prompt();
    line[0] = 0;
    int rc;
    for (;;) {
        char c;
        rc = read_command(&c);
        if (rc != 1) { used = 0; break; }
        if (c == '\n' || c == '\r') {
            if (editing) put("\n");
            break;
        }
        if (overflow) {
            /* Once input was lost only an explicit line reset can make
             * the visible prefix safe to edit or submit again. */
            if (editing && c == 21) {
                move_cursor(pos, 'D');
                put("\033[K");
                used = pos = depth = esc = overflow = 0;
                line[0] = 0;
            }
            continue;
        }
        if (!editing) {
            if (used + 1 == sizeof line || !c) overflow = 1;
            else line[used++] = c;
            continue;
        }
        unsigned old = pos;
        if (esc) {
            if(esc==1&&(c=='['||c=='O')){
                esc=2;esc_arg=esc_mod=esc_second=0;continue;
            }
            if(esc==2&&c>='0'&&c<='9'){
                unsigned *value=esc_second?&esc_mod:&esc_arg;
                if(*value<100)*value=*value*10+(unsigned)(c-'0');
                continue;
            }
            if(esc==2&&c==';'&&!esc_second){esc_second=1;continue;}
            if(esc==2){
                if(c=='C'&&esc_mod==5)c=29;
                else if(c=='D'&&esc_mod==5)c=28;
                else if(c=='~'&&esc_arg==3)c=4;
                else c=c=='A'?16:c=='B'?14:c=='C'?6:c=='D'?2:c=='H'?1:c=='F'?5:0;
            }else c=0;
            esc = 0;
        }
        if (c == 27) { esc = 1; continue; }
        if (c == 1 || c == 5 || c == 2 || c == 6 || c == 28 || c == 29) {
            if (c == 1) pos = 0;
            if (c == 5) pos = used;
            if (c == 2 && pos) pos--;
            if (c == 6 && pos < used) pos++;
            if (c == 28) pos = terminal_word_left(line,pos);
            if (c == 29) pos = terminal_word_right(line,pos,used);
            move_cursor(old > pos ? old-pos : pos-old, old > pos ? 'D' : 'C');
            continue;
        }
        if (c == 16 || c == 14) {
            if (c == 16 && depth < history_count) {
                if (!depth) copy_str(draft, line);
                ++depth;
            } else if (c == 14 && depth) --depth;
            else continue;
            copy_str(line, depth ? history_at(depth) : draft);
            used = pos = text_len(line);
        } else if (c == 9) {
            if(pos==used){
                complete_word(&used);
                pos=used;
            }else if(line[pos]==' '){
                char tail[SHELL_LINE_CAP];
                unsigned suffix=used-pos;
                copy_str(tail,line+pos);
                unsigned prefix=pos;
                line[prefix]=0;
                complete_word(&prefix);
                if(prefix>pos&&line[prefix-1]==' ')--prefix;
                if(prefix+suffix>=SHELL_LINE_CAP)prefix=pos;
                copy_str(line+prefix,tail);
                pos=prefix;used=prefix+suffix;
            }else continue;
        } else if (c == 4 || c == 8 || c == 127) {
            if (c == 4 && !used) { rc = 0; break; }
            if (c != 4) { if (!pos) continue; pos--; }
            if (pos == used) continue;
            for (unsigned i = pos; i < used; ++i) line[i] = line[i+1];
            used--;
        } else if (c == 23) {
            unsigned from=terminal_word_left(line,pos);
            if(from==pos)continue;
            for(unsigned i=pos;i<=used;i++)line[from+i-pos]=line[i];
            used-=pos-from;pos=from;
        } else if (c == 12) {
            put("\033[H\033[2J\033[3J");
            write_prompt();
            put(line);
            move_cursor(used-pos,'D');
            continue;
        } else if (c == 21) {
            for (unsigned i = pos; i <= used; i++) line[i-pos] = line[i];
            used -= pos;
            pos = 0;
        } else if (c == 11) {
            used = pos;
            line[used] = 0;
        } else if (c >= 32 && c <= 126) {
            if (used + 1 == sizeof line) {
                overflow = 1;
                put("\a");
                continue;
            }
            for (unsigned i = used; i > pos; --i) line[i] = line[i-1];
            line[pos++] = c;
            line[++used] = 0;
            if (pos == used) { sys_write(1, &c, 1); continue; }
        } else continue;
        move_cursor(old, 'D');
        put(line);
        put("\033[K");
        move_cursor(used - pos, 'D');
    }
    if (editing) tcsetattr(0, TCSETS, &saved);
    line[used] = 0;
    if (!rc) return -1;
    if (rc == -EINTR_ && editing) { command_status = 130; put("^C\n"); }
    if (overflow && rc == 1) {
        command_too_long();
        return 0;
    }
    if (used && editing && line[0] != ' ') {
        remember_line(used + 1);
        history_save(used);
    }
    return used;
}
