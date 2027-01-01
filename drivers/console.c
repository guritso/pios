#include "pios/bootctl.h"
#include "pios/memory.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pios.h"
#define PIOS_INPUT_DRIVER
#include "pios/input.h"
#define PIOS_DISPLAY_DRIVER
#include "drivers/video/windows.h"
#include "pios/net.h"
#include "pios/storage.h"
#include "pios/keys.h"
#include "pios/keymap.h"
#include "pios/console_actions.h"
#ifdef PIOS_PAN
#define PIOS_AUDIO_DRIVER
#include "pios/audio.h"
#endif
#include "drivers/video/lcd.h"
#include "drivers/video/idle.h"
#include "drivers/input/keypad.h"
#include "drivers/input/keylight.h"
#include "drivers/power/power.h"
#ifdef PIOS_NOR_BOOT
#include "drivers/video/boot.h"
#endif

enum { COMMANDS=16, SCROLLBACK=64, LOCAL_VTS=4, HISTORY_BYTES=2048 };
enum { OVERLAY_NONE, OVERLAY_TEXT, OVERLAY_TOP };
struct console_view {
    int tty, initialized, raw_pending, selecting, overlay, repeat_ping, reading, input_overflow, nav, ctrl;
    char history[HISTORY_BYTES], input[LINE], commands[COMMANDS][LINE], draft[LINE];
    char live_ticket[NET_TICKET + 1], live[LINE];
    char snapshot[MAX_ROWS][MAX_COLS + 1], overlay_text[MSG], live_progress[64];
    uint8_t text_start[MSG], text_len[MSG];
    unsigned next_cmd, count, depth, history_head, history_used, saved_rows, offset;
    unsigned last_refresh, view_offset, view_rows, used, cursor, draft_cursor;
    unsigned last_key, when, edited_at, tap_mode, tap_pos, symbol;
    struct local_prompt prompt;
};
static struct console_view tty1, *views[LOCAL_VTS] = {&tty1}, *vt = &tty1;
static int cursor_x __attribute__((used));
static int dirty = 1, power_menu, pc_media, locked;
int console_set_prompt(int tty, const struct local_prompt *prompt)
{
    unsigned id = tty_vt_number(tty);
    if (!id || !views[id - 1]) return -ENODEV_;
    struct console_view *v = views[id - 1];
    if (v->prompt.error_marker != prompt->error_marker ||
        strcmp(v->prompt.directory, prompt->directory)) {
        v->prompt = *prompt;
        if (v == vt) dirty = 1;
    }
    return 0;
}

static void prompt_directory(char *dir)
{
    if (*vt->prompt.directory) { strcpy(dir, vt->prompt.directory); return; }
    proc_shell_cwd(vt->tty, dir, PATH_CAP);
    if (!strncmp(dir, "/root", 5) && (!dir[5] || dir[5] == '/')) {
        memmove(dir + 1, dir + 5, strlen(dir + 5) + 1);
        dir[0] = '~';
    }
}
static void recall(int up)
{
    if (up && vt->depth < vt->count) {
        if (!vt->depth) {
            strcpy(vt->draft, vt->input);
            vt->draft_cursor = vt->cursor;
        }
        ++vt->depth;
    } else if (!up && vt->depth) {
        --vt->depth;
    } else
        return;
    strcpy(vt->input, vt->depth ? vt->commands[(vt->next_cmd + COMMANDS - vt->depth) % COMMANDS] : vt->draft);
    vt->used = strlen(vt->input);
    vt->cursor = vt->depth ? vt->used : vt->draft_cursor;
}

int console_history_add(int tty, const char *text)
{
    unsigned id = tty_vt_number(tty);
    if (!id || !views[id - 1]) return -ENODEV_;
    struct console_view *v = views[id - 1];
    if (!*text || *text == ' ') return 0;
    for (unsigned i = 0; text[i]; i++)
        if (i >= LINE - 1 || text[i] < 32 || text[i] > 126) return -EINVAL_;
    if (!v->count || strcmp(text, v->commands[(v->next_cmd + COMMANDS - 1) % COMMANDS])) {
        strcpy(v->commands[v->next_cmd], text);
        v->next_cmd = (v->next_cmd + 1) % COMMANDS;
        if (v->count < COMMANDS) ++v->count;
    }
    return 0;
}

/* Keep hard line boundaries and rewrap on display changes. Storing text
 * rather than prior screen rows prevents truncation and cumulative wraps
 * when moving between portrait and landscape. */
static unsigned history_scan(const struct console_view *view,char (*out)[MAX_COLS+1],int first,unsigned rows)
{
    char line[MAX_COLS+1];
    unsigned col=0,index=0,cols=COLS;
    for(unsigned i=0;i<view->history_used;i++){
        char c=view->history[(view->history_head+i)&(HISTORY_BYTES-1)];
        if(c=='\n' || col==cols){
            int dst=(int)index-first;
            if(out && dst>=0 && (unsigned)dst<rows){
                memcpy(out[dst],line,col);
                out[dst][col]=0;
            }
            ++index;col=0;
        }
        if(c!='\n')line[col++]=c;
    }
    /* append_output stores a terminal newline; a partially evicted head
     * can still be displayed using exactly the same visual-row iterator. */
    if(col){
        int dst=(int)index-first;
        if(out && dst>=0 && (unsigned)dst<rows){memcpy(out[dst],line,col);out[dst][col]=0;}
        ++index;
    }
    return index;
}
static unsigned history_update(struct console_view *view)
{
    unsigned total=history_scan(view,NULL,0,0);
    unsigned extra=total>ROWS ? total-ROWS : 0;
    view->saved_rows=extra>SCROLLBACK?SCROLLBACK:extra;
    if(view->offset>view->saved_rows)view->offset=view->saved_rows;
    return total;
}
static void history_byte(struct console_view *view,char c)
{
    if(view->history_used>=HISTORY_BYTES){
        view->history_head=(view->history_head+1)&(HISTORY_BYTES-1);
        --view->history_used;
    }
    view->history[(view->history_head+view->history_used++)&(HISTORY_BYTES-1)]=c;
}

void lcd_appinit(void)
{
    sys_data.display.w2 = sys_data.display.w1;
    sys_data.display.h2 = sys_data.display.h1;
}
void keytrn_init(void) { keypad_init(); }
__attribute__((noinline, used)) void brightness(unsigned n) { sys_brightness(n); }

static void append_output(struct console_view *view,const char *s)
{
    unsigned col=0,added=0,cols=COLS;
    int final_newline=0;
    do {
        char c=*s;
        if(!c)break;
        final_newline=c=='\n';
        if(final_newline || col==cols){++added;col=0;}
        if(!final_newline){c=(c>=32 && c<=126)?c:'?';++col;}
        history_byte(view,c);++s;
    }while(*s);
    if(!final_newline){history_byte(view,'\n');++added;}
    if(view->reading){view->offset+=added;history_update(view);}
    if(view==vt)dirty=1;
}
/* Pre-login output has its own small viewport. It cannot enter a user's
 * scrollback, acquire a cursor, or replace output on another terminal. */
#include "drivers/video/boot-font.h"
#include "pios/release.h"
enum { BOOT_ROWS=14, BOOT_COLS=29, BOOT_ACCENT=0x36f9, BOOT_FAIL=0xfb69, BOOT_WAIT=0xfe29 };
struct boot_row {
    char text[BOOT_COLS+1];
    uint16_t marker;
};
static struct boot_row boot_rows[BOOT_ROWS];
static unsigned boot_head, boot_count;
static char boot_title[20], boot_source[12];

void console_boot_header(const char *source)
{
#ifdef PIOS_NOR_BOOT
    if(kernel_release)
        snprintf(boot_title,sizeof boot_title,"PiOS %u.%u.%u",release_major(kernel_release),
                 release_minor(kernel_release),release_patch(kernel_release));
    else
#endif
        strcpy(boot_title,"PiOS");
    snprintf(boot_source,sizeof boot_source,"%s",!strcmp(source,"USB")?"RAM":source);
}

void console_boot_row(const char *s,int result,unsigned marked)
{
    if(!console_boot_active())return;
    do {
        struct boot_row *r=&boot_rows[boot_head];
        unsigned n=0;
        while(*s && *s!='\n' && n<BOOT_COLS){
            unsigned char c=*s++;
            r->text[n++]=(c>=32 && c<=126)?c:'?';
        }
        r->text[n]=0;
        r->marker=!marked?0:result<0?BOOT_FAIL:result>0?BOOT_WAIT:BOOT_ACCENT;
        boot_head=(boot_head+1)%BOOT_ROWS;
        if(boot_count<BOOT_ROWS)++boot_count;
        if(*s=='\n')++s;
        marked=0;
    }while(*s);
    dirty=1;
}

void console_boot_clear(void)
{
    memset(boot_rows,0,sizeof boot_rows);
    boot_head=boot_count=0;
    dirty=1;
}

__attribute__((noinline,used))
static void boot_line(int x,int y,const char *text,uint16_t color)
{
    uint16_t palette[16];
    for(unsigned a=0;a<16;a++)
        palette[a]=((((color>>11)*a+7)/15)<<11) |
                   (((((color>>5)&63)*a+7)/15)<<5) | (((color&31)*a+7)/15);
    for(;*text && x+5<=(int)output_width();++text,x+=5){
        unsigned c=(unsigned char)*text;
        const uint8_t *g=boot_font[(c>=32&&c<=126?c:'?')-32];
        for(unsigned i=0;i<50;i++){
            unsigned a=i&1?g[i/2]&15:g[i/2]>>4;
            frame[position(x+i%5,y+i/5)]=palette[a];
        }
    }
}

static void draw_boot_rows(void)
{
    unsigned width=output_width(),cols=(width-15)/5,limit=(output_height()-18)/11;
    unsigned count=0,start=(boot_head+BOOT_ROWS-boot_count)%BOOT_ROWS;
    for(unsigned i=0;i<boot_count;i++){
        unsigned n=strlen(boot_rows[(start+i)%BOOT_ROWS].text);
        count+=n?(n+cols-1)/cols:1;
    }
    unsigned skip=count>limit?count-limit:0,index=0;
    static const uint8_t pi[]={0x7e,0xff,0x24,0x24,0x24,0x45,0x46};
    for(unsigned y=0;y<7;y++)
        for(unsigned x=0;x<8;x++)
            if(pi[y]&(128>>x))plot_pixel(4+x,4+y,BOOT_ACCENT);
    boot_line(15,3,boot_title,0xffff);
    boot_line(width-4-5*strlen(boot_source),3,boot_source,BOOT_ACCENT);
    for(unsigned x=4;x<width-4;x++)plot_pixel(x,14,0x19c8);
    for(unsigned i=0;i<boot_count;i++){
        const struct boot_row *r=&boot_rows[(start+i)%BOOT_ROWS];
        unsigned off=0,len=strlen(r->text);
        do{
            unsigned n=len-off;
            if(n>cols)n=cols;
            if(index>=skip){
                int y=17+(index-skip)*11;
                char line[BOOT_COLS+1];
                memcpy(line,r->text+off,n);line[n]=0;
                if(!off && r->marker){
                    static const uint8_t icons[][5]={{0,1,2,20,8},{14,17,17,17,14},{17,10,4,10,17}};
                    const uint8_t *icon=icons[r->marker==BOOT_FAIL?2:r->marker==BOOT_WAIT?1:0];
                    for(unsigned j=0;j<5;j++)
                        for(unsigned x=0;x<5;x++)
                            if(icon[j]&(16>>x))plot_pixel(5+x,y+2+j,r->marker);
                }
                boot_line(14,y,line,r->marker==BOOT_FAIL?BOOT_FAIL:0xe73c);
            }
            ++index;off+=n;
        }while(off<len);
    }
}

void output(const char *s)
{
    if (console_boot_initializing()) console_boot_row(s, 0, 0);
    else append_output(vt, s);
}

#include "drivers/video/fb.h"

static int paused_owner(int pid)
{
    struct proc *p = pid ? proc_by_pid(pid) : NULL;
    return p && p->state == PROC_STOPPED;
}

/* Match the visible VT and input routing; an inactive VT, lock, or
 * console modal must never leave the camera acquiring in the background. */
int console_camera_target(int *target)
{
    if(locked||power_menu||pc_media)return -1;
    *target=input_owner && !paused_owner(input_owner) ? wm_input_target_pid() : 0;
    return vt->tty;
}

/* A hold is effective only on the actually visible display owner. The
 * compositor cannot hold the screen on behalf of a different focused app.
 * Modal power/lock controls and stopped graphical jobs take precedence. */
int display_idle_inhibitor(void)
{
    if(!fb_owner || power_menu || locked || pc_media)return 0;
    int pid=wm_owner==fb_owner ? wm_idle_inhibitor() : -1;
    if(pid<0)pid=fb_keep_awake_get() ? fb_owner : 0;
    if(!pid)return 0;
    struct proc *owner=proc_by_pid(fb_owner);
    if(!owner || owner->state==PROC_STOPPED || owner->state==PROC_ZOMBIE ||
       owner->state==PROC_UNUSED)return 0;
    return pid;
}

/* Top half: one-shot ACK, then request the scheduler bottom half. */
__attribute__((noinline, used)) int display_irq(void)
{
    if (platform != VITA_BOARD || !vita_lcdc_ack_irq()) return 0;
    tasks[TASK_LCD].next = uptime_ms;
    return !tasks[TASK_LCD].paused;
}

static void redraw_overlay(void);
static void reflow_overlay(void);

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
    static int saved_owner;
    if(rotation!=requested_rotation){
        /* No LCDC source is live here. Invalidate the previous physical
         * image before remapping retained logical sources to the new output.
         * A direct client's pages are its canonical source, not the desktop. */
        restore_base();
        fb_cache_source();
        rotation=requested_rotation;
        last_plane.pixels=NULL;
        previous_valid=0;
        overlay_render();
        overlay_pending=1;
        wm_output_changed();
        dirty=1;
        if(vt->overlay==OVERLAY_TEXT)reflow_overlay();
        else if(vt->overlay)redraw_overlay();
        if(fb_owner && !paused){
            if(wm_direct_active())fb_consume_pending();
            else {fb_render_source();pending_frame=1;}
        }
    }
    if(saved_owner && (!paused || saved_owner!=fb_owner)){
        if(saved_owner==fb_owner && fb_owner){
            if(wm_direct_active()){wm_output_changed();fb_consume_pending();}
            else {fb_render_source();pending_frame=1;}
        }
        saved_owner=0;
        dirty=1;
    }
    if(paused && !saved_owner){
        fb_cache_source();
        saved_owner=fb_owner;
        fb_consume_pending();
        dirty=1;
    }
    int overlay_paused=app_overlay.pixels && paused_owner(overlay_owner);
    display_stats_tick(paused ? 0 : fb_owner);
    /* Retire DMA before pacing. Keep pending scenes and overlay damage
     * intact until a slot is available; static scenes generate no traffic. */
    int direct_damage = !paused && wm_direct_pending();
    if (fb_owner && !paused && (!console_boot_active() || fb_has_frame) &&
        (pending_frame || direct_damage || overlay_pending ||
         overlay_visible != !!(app_overlay.pixels && !overlay_paused))) {
        unsigned delay=presentation_delay();
        if (delay) { tasks[TASK_LCD].next=uptime_ms+delay; return; }
    }
    int plane_changed = overlay_tick(overlay_paused);
    if (fb_owner && !paused) {
        if (!pending_frame && direct_damage) wm_direct_prepare();
        /* Opening fb0 normally queues a clear frame. During the initial
         * login retain the real boot scene until the client writes pixels.
         * A client waiting for writability must still be able to proceed. */
        if (console_boot_active() && !fb_has_frame) {
            fb_consume_pending();
            return;
        }
        if (pending_frame || plane_changed) {
            frame = !pending_frame && base_on_front ? previous_frame : back;
            present(pending_frame);
            if (pending_frame) console_boot_handoff();
            fb_consume_pending();
        }
        if(wm_direct_pending()) fb_present_kick();
        return;
    }
    char dir[PATH_CAP], prompt_text[PATH_CAP + 3];
    static int was_visible;
    int accepting = *vt->live && tty_keypad_reading(vt->tty);
    int visible = !locked && !power_menu && !pc_media && (!*vt->live || accepting) && !vt->reading && (uptime_ms - vt->edited_at) % 1000 < 500;
    if (!dirty && was_visible == visible) {
        if (plane_changed) {
            frame = base_on_front ? previous_frame : back;
            present(0);
        }
        return;
    }
    was_visible = visible;
    dirty = 0;
    base_on_front = 0;
    frame = back;
    memset(frame, 0, FRAME_BYTES);
    const int left=(output_width()-COLS*CELL_W)/2;
    const int prompt=output_height()-CELL_H-2;
    cursor_x = -1;
    if (console_boot_active()) {
        draw_boot_rows();
        present(1);
        return;
    }
    char visible_text[MAX_ROWS][MAX_COLS+1]={{0}};
    if(!vt->overlay){
        unsigned total=history_update(vt);
        history_scan(vt,visible_text,(int)total-(int)ROWS-(int)vt->offset,ROWS);
    }
    for(unsigned i=0;i<ROWS;i++){
        const char *row=vt->overlay ? vt->snapshot[i] : visible_text[i];
        uint16_t color = 0xffff;
        if (vt->overlay == OVERLAY_TOP) {
            if (!strncmp(row, "top ", 4) || !strncmp(row, "  PID", 5) ||
                !strcmp(row, "SYSTEM TASKS"))
                color = 0x67fa;
            else if (!strncmp(row, "CPU ", 4) || !strncmp(row, "RAM ", 4) || !strncmp(row, "VRAM ", 5) ||
                     !strncmp(row, "Swap ", 5))
                color = 0x4fc0;
        }
        line_at(left, 2 + i * CELL_H, row, color);
    }
    if (power_menu || locked || pc_media) {
        line_at(left, prompt, power_menu ? "Power off? OK / Back" :
                locked ? "Keypad locked" : "PC media", 0xffff);
        present(1);
        return;
    }
    if (vt->selecting) {
        char choice[MAX_COLS + 1];
        snprintf(choice, sizeof choice, "Symbol %u/%u: %c   OK/Back", vt->symbol + 1,
                 (unsigned)sizeof terminal_symbols - 1, terminal_symbols[vt->symbol]);
        line_at(left, prompt, choice, 0xffff);
        present(1);
        return;
    }
    if ((*vt->live && !accepting) || vt->reading) { present(1); return; }
    if (accepting) strcpy(prompt_text, "> ");
    else {
        prompt_directory(dir);
        snprintf(prompt_text, sizeof prompt_text, "%s $ ", dir);
    }
    /* Treat the prompt and the command as one horizontally scrolling line.
     * Preserve the caret cell even after a long path or a long command. */
    unsigned plen = strlen(prompt_text), caret = plen + vt->cursor;
    unsigned skip = caret >= COLS ? caret - (COLS - 1) : 0;
    if (skip < plen) {
        if (!accepting && vt->prompt.error_marker && skip <= plen - 2) {
            prompt_text[plen - 2] = 0; /* Draw only the status marker red. */
            line_at(left, prompt, prompt_text + skip, 0xffff);
            line_at(left + (plen - 2 - skip) * CELL_W, prompt, "$", 0xf800);
        } else line_at(left, prompt, prompt_text + skip, 0xffff);
    }
    unsigned xcells = skip < plen ? plen - skip : 0;
    line_at(left + xcells * CELL_W, prompt, vt->input + (skip > plen ? skip - plen : 0), 0xffff);
    if (visible) {
        cursor_x = left + (caret - skip) * CELL_W;
        /* A normal reverse-video block cursor preserves the glyph under it. */
        for (int y = prompt; y < prompt + CELL_H; ++y)
            for (int x = cursor_x; x < cursor_x + CELL_W; ++x)
                frame[position(x, y)] ^= 0xffff;
    }
    present(1);
}

static void navigate(int key)
{
    int up = key == VITA_UP;
    vt->last_key = 0;
    if (vt->reading) {
        if (up && (history_update(vt),vt->offset < vt->saved_rows))
            ++vt->offset;
        else if (key == VITA_DOWN && vt->offset)
            --vt->offset;
    } else if (key == VITA_LEFT || key == VITA_RIGHT) {
        if (up || key == VITA_LEFT) {
            if (vt->cursor)
                --vt->cursor;
        } else if (vt->cursor < vt->used)
            ++vt->cursor;
    } else
        recall(up);
    vt->edited_at = uptime_ms;
    dirty = 1;
}

static void insert(char c)
{
    if (vt->used == LINE - 1) {
        vt->input_overflow = 1;
        return;
    }
    memmove(vt->input + vt->cursor + 1, vt->input + vt->cursor, vt->used - vt->cursor + 1);
    vt->input[vt->cursor++] = c;
    ++vt->used;
}

static void complete(void)
{
    // Only complete at a word boundary. Keep all later arguments intact.
    if (vt->cursor < vt->used && vt->input[vt->cursor] != ' ')
        return;
    char prefix[LINE], choices[MSG];
    memcpy(prefix, vt->input, vt->cursor);
    prefix[vt->cursor] = 0;
    shell_tab_tty(vt->tty, prefix, choices);
    unsigned n = strlen(prefix);
    if (vt->cursor < vt->used && n && prefix[n - 1] == ' ')
        --n;
    if (n + vt->used - vt->cursor < LINE) {
        memmove(vt->input + n, vt->input + vt->cursor, vt->used - vt->cursor + 1);
        memcpy(vt->input, prefix, n);
        vt->used = n + vt->used - vt->cursor;
        vt->cursor = n;
    }
    if (*choices)
        output(choices);
}

static unsigned word_left(unsigned pos)
{
    return terminal_word_left(vt->input,pos);
}

static unsigned word_right(unsigned pos)
{
    return terminal_word_right(vt->input,pos,vt->used);
}

static void erase_to_cursor(unsigned from)
{
    if (from >= vt->cursor)
        return;
    memmove(vt->input + from, vt->input + vt->cursor, vt->used - vt->cursor + 1);
    vt->used -= vt->cursor - from;
    vt->cursor = from;
}

static void clear_screen(void)
{
    memset(vt->history, 0, sizeof vt->history);
    vt->saved_rows=vt->offset=vt->history_head=vt->history_used=0;
}

static void clear_line(void)
{
    vt->edited_at = uptime_ms;
    vt->used = vt->cursor = vt->last_key = vt->depth = vt->offset = 0;
    vt->input_overflow = vt->selecting = vt->raw_pending = 0;
    vt->ctrl = 0;
    vt->reading = 0;
    vt->input[0] = 0;
    dirty = 1;
}

static void stop_live(void)
{
    if (*vt->live) {
        if (*vt->live_ticket) {
            char reply[MSG];
            tty_foreground(vt->tty, vt->live_ticket, 1, reply);
            vt->live_ticket[0] = 0;
        }
        vt->live[0] = 0;
        vt->overlay = vt->repeat_ping = 0;
        vt->view_offset = vt->view_rows = 0;
        output("^C");
    }
    clear_line();
}

static void redraw_overlay(void)
{
    if (vt->overlay == OVERLAY_TOP) {
        if(COLS==MAX_COLS)
            vt->view_rows=proc_top_page(&vt->view_offset,&vt->snapshot[0][0],ROWS,sizeof vt->snapshot[0]);
        else{
            char compact[MAX_ROWS*(MAX_COLS+1)];
            unsigned stride=COLS+1;
            vt->view_rows=proc_top_page(&vt->view_offset,compact,ROWS,stride);
            for(unsigned i=0;i<ROWS;i++)memcpy(vt->snapshot[i],compact+i*stride,stride);
        }
    } else {
        if (vt->view_offset > (vt->view_rows > ROWS ? vt->view_rows - ROWS : 0))
            vt->view_offset = vt->view_rows > ROWS ? vt->view_rows - ROWS : 0;
        memset(vt->snapshot, 0, sizeof vt->snapshot);
        for (unsigned i = 0; i < ROWS && vt->view_offset + i < vt->view_rows; ++i) {
            unsigned idx = vt->view_offset + i;
            memcpy(vt->snapshot[i], vt->overlay_text + vt->text_start[idx], vt->text_len[idx]);
        }
    }
    dirty = 1;
}

static void reflow_overlay(void)
{
    vt->view_rows = 0;
    for (unsigned i = 0; vt->overlay_text[i];) {
        unsigned start = i;
        while (vt->overlay_text[i] && vt->overlay_text[i] != '\n' && i - start < COLS) ++i;
        vt->text_start[vt->view_rows] = (uint8_t)start;
        vt->text_len[vt->view_rows++] = (uint8_t)(i - start);
        if (vt->overlay_text[i] == '\n') ++i;
    }
    vt->overlay=OVERLAY_TEXT;
    redraw_overlay();
}
static void show_overlay(const char *text)
{
    snprintf(vt->overlay_text,sizeof vt->overlay_text,"%s",text);
    reflow_overlay();
}

static void scroll_overlay(int up)
{
    if (up && vt->view_offset) --vt->view_offset;
    else if (!up && vt->view_offset + ROWS < vt->view_rows) ++vt->view_offset;
    else return;
    redraw_overlay();
}

static void start_top(void)
{
    strcpy(vt->live, "top");
    vt->overlay = OVERLAY_TOP;
    vt->view_offset = 0;
    vt->last_refresh = uptime_ms;
    proc_top_sample(1);
    redraw_overlay();
}

static void live_tick(void)
{
    if (!*vt->live) return;
    if (vt->overlay == OVERLAY_TOP) {
        if (uptime_ms - vt->last_refresh >= 1000) {
            vt->last_refresh = uptime_ms;
            proc_top_sample(0);
            redraw_overlay();
        }
        return;
    }
    char reply[MSG];
    if (*vt->live_ticket) {
        tty_foreground(vt->tty, vt->live_ticket, 0, reply);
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
            if (!vt->overlay || strcmp(status, vt->live_progress)) {
                strncpy(vt->live_progress, status, sizeof vt->live_progress - 1);
                vt->live_progress[sizeof vt->live_progress - 1] = 0;
                vt->overlay = 1;
                show_overlay(vt->live_progress);
            }
            return;
        }
        vt->overlay = 0;
        vt->live_progress[0] = 0;
        vt->live_ticket[0] = 0;
        vt->raw_pending = 0;
        const unsigned prefix = sizeof TTY_JOB_DONE - 1;
        const char *result = !strncmp(reply, TTY_JOB_DONE, prefix) ? reply + prefix : reply;
        if ((!strcmp(vt->live, "top") && !strncmp(result, "top ", 4)) ||
            ((!strcmp(vt->live, "df") || !strcmp(vt->live, "df -h")) && !strncmp(result, "SD scan ", 8))) {
            vt->overlay = 1;
            show_overlay(result);
            return;
        }
        output(result);
        if (!vt->repeat_ping) {
            vt->live[0] = 0;
            dirty = 1;
            return;
        }
    }
    if (uptime_ms - vt->last_refresh < 1000) return;
    vt->last_refresh = uptime_ms;
    shell_submit(vt->tty, vt->live, reply);
    if ((!strcmp(vt->live, "top") && !strncmp(reply, "top ", 4)) ||
        ((!strcmp(vt->live, "df") || !strcmp(vt->live, "df -h")) && !strncmp(reply, "SD scan ", 8))) {
        vt->overlay = 1;
        show_overlay(reply);
    }
    else if (!strncmp(reply, TTY_JOB_PREFIX, sizeof TTY_JOB_PREFIX - 1))
        strcpy(vt->live_ticket, reply + sizeof TTY_JOB_PREFIX - 1);
    else {
        vt->live[0] = 0;
        vt->overlay = vt->repeat_ping = 0;
        output(reply);
        dirty = 1;
    }
}

static void login_tick(void)
{
    char reply[MSG];
    tty_vt_login_output(vt->tty, reply);
    if (!strncmp(reply, TTY_JOB_PREFIX, sizeof TTY_JOB_PREFIX - 1)) {
        strcpy(vt->live, "login");
        strcpy(vt->live_ticket, reply + sizeof TTY_JOB_PREFIX - 1);
        vt->last_refresh = uptime_ms;
        dirty = 1;
    } else if (*reply) output(reply);
}

static int ctrl_code(int k)
{
    int code=terminal_ctrl((unsigned)k,vt->ctrl);
    return code>0?0x100+code:code;
}

static void apply_ctrl(int code)
{
    vt->ctrl = 0;
    vt->last_key = 0;
    vt->edited_at = uptime_ms;
    dirty = 1;
    switch (code) {
    case 0x101:
        vt->cursor = 0;
        break;
    case 0x103:
        stop_live();
        break;
    case 0x105:
        vt->cursor = vt->used;
        break;
    case 0x10b:
        vt->used = vt->cursor;
        vt->input[vt->used] = 0;
        break;
    case 0x10c:
        clear_screen();
        break;
    case 0x115:
        if (vt->input_overflow) clear_line();
        else erase_to_cursor(0);
        break;
    case 0x117:
        erase_to_cursor(word_left(vt->cursor));
        break;
    case 0x11c:
        vt->cursor = word_left(vt->cursor);
        break;
    case 0x11d:
        vt->cursor = word_right(vt->cursor);
        break;
    }
}

static void enter_line(int accepting)
{
    if (vt->input_overflow) {
        output("E2BIG: input not sent");
        clear_line();
        return;
    }
    if (accepting) {
        tty_keypad_input(vt->tty, vt->input, '\n');
        clear_line();
        return;
    }
    char reply[MSG];
    if (!vt->used)
        return;
    console_history_add(vt->tty, vt->input);
    vt->depth = 0;
    char echo[PATH_CAP + LINE + 5], dir[PATH_CAP];
    prompt_directory(dir);
    snprintf(echo, sizeof echo, "%s $ %s", dir, vt->input);
    output(echo);
    if (!strcmp(vt->input, "top")) {
        start_top();
        vt->cursor = vt->used = 0;
        vt->input[0] = 0;
        return;
    }
    vt->view_offset = vt->view_rows = 0;
    shell_submit(vt->tty, vt->input, reply);
    if ((!strcmp(vt->input, "top") && !strncmp(reply, "top ", 4)) ||
        ((!strcmp(vt->input, "df") || !strcmp(vt->input,"df -h")) && !strncmp(reply,"SD scan ",8))) {
        strcpy(vt->live, vt->input);
        vt->last_refresh = uptime_ms;
        vt->overlay = 1;
        show_overlay(reply);
    } else if (!strncmp(reply, TTY_JOB_PREFIX, sizeof TTY_JOB_PREFIX - 1)) {
        vt->repeat_ping = !strcmp(vt->input, "ping") || !strncmp(vt->input, "ping ", 5);
        strcpy(vt->live_ticket, reply + sizeof TTY_JOB_PREFIX - 1);
        strcpy(vt->live, vt->input);
        vt->last_refresh = uptime_ms;
    } else if (!strcmp(reply, CLEAR_SCREEN))
        clear_screen();
    else if (*reply)
        output(reply);
    vt->cursor = vt->used = 0;
    vt->input[0] = 0;
}

enum { HOLD_MS = KEY_HOLD_MS, REPEAT_MS = KEY_REPEAT_MS, TAP_MS = KEY_TAP_MS, CANDIDATE_SOS = VITA_UNKNOWN };
/* Gestures belong to the physical seat, not to the process on the active VT. */
static struct { int key, fired; unsigned since, repeat; } gesture;
static int fn_down, green_down, green_used, fn_once;
static unsigned green_since;
static unsigned char intercepted[128], raw_down[128];
static int red_last, red_armed, red_used, modal_job;
static unsigned red_since;
static int power_recipient;
/* Global virtual actions must run in the outer seat loop, not inside
 * an FD write syscall (launching a shortcut can load a new ELF). */
static unsigned virtual_action;
static int virtual_owner, virtual_tty;

static void cancel_compose(void) { vt->last_key = 0; }

/* Give up graphics/input ownership using the same job control as Ctrl+Z;
 * the job retains its descriptors and can be resumed with fg. */
static void release_game_keys(void)
{
    for (unsigned i = 0; i < sizeof raw_down; i++) {
        if (raw_down[i]) {
            if (input_owner && !paused_owner(input_owner)) input_key((int)i, 0);
            raw_down[i] = 0;
        }
    }
}

static int stop_graphics(void)
{
    int pid = fb_owner && !paused_owner(fb_owner) ? fb_owner :
              input_owner && !paused_owner(input_owner) ? input_owner : 0;
    if (pid) { release_game_keys(); proc_suspend_group(pid); }
    return pid;
}

static void end_modal(void)
{
    power_menu = pc_media = 0;
    if (modal_job) proc_resume_group(modal_job);
    modal_job = 0;
    dirty = 1;
}

static void select_vt(unsigned slot)
{
    if (slot >= LOCAL_VTS) return;
    console_boot_handoff();
    if (pc_media || power_menu) end_modal();
    struct console_view *next = views[slot];
    if (!next) {
        next = kcalloc(MEM_TTY, 1, sizeof *next);
        if (!next) { output("ENOMEM"); return; }
        int tty = tty_vt_prepare(slot);
        if (tty < 0) { free(next); output(errno_text(tty)); return; }
        next->tty = tty;
        views[slot] = next;
    }
    stop_graphics();
    struct console_view *old = vt;
    int fresh = !next->initialized && next != &tty1;
    vt = next;
    if(vt->overlay==OVERLAY_TEXT)reflow_overlay();
    else if(vt->overlay)redraw_overlay();
    int login = tty_vt_login(vt->tty);
    if (login < 0) output(errno_text(login));
    if (fresh) vt->initialized = 1;
    old->ctrl = old->last_key = 0;
    gesture.key = 0;
    vt->edited_at = uptime_ms;
    dirty = 1;
}

static void suspend_local(void)
{
    console_boot_handoff();
    if (stop_graphics()) return;
    if (*vt->live_ticket) {
        char result[MSG];
        tty_foreground(vt->tty, vt->live_ticket, 2, result);
        if (!strncmp(result, TTY_JOB_DONE, sizeof TTY_JOB_DONE - 1))
            output(result + sizeof TTY_JOB_DONE - 1);
    }
}

static void interrupt_local(void)
{
    int pid = input_owner && !paused_owner(input_owner) ? input_owner :
              fb_owner && !paused_owner(fb_owner) ? fb_owner : 0;
    if (pid) proc_interrupt_group(pid);
    else stop_live();
}

static void raw_bytes(const char *s)
{
    while (*s) tty_keypad_input(vt->tty, "", (unsigned char)*s++);
}

static void finish_raw(void)
{
    if (vt->raw_pending) {
        tty_keypad_input(vt->tty, "", vt->raw_pending);
        vt->raw_pending = 0;
        cancel_compose();
    }
}

static void chord(int key)
{
    if (key == '#') {
        locked = !locked;
        if (locked) {
            /* Do not strand pressed keys in a game when the lock takes over. */
            release_game_keys();
        }
        dirty = 1;
        return;
    }
    if (locked || power_menu) return;
    switch (key) {
    case VITA_UP:   display_backlight_set(light > 90 ? 100 : light + 10); break;
    case VITA_DOWN: display_backlight_set(light <= 10 ? 1 : light - 10); break;
    case VITA_OK: select_vt(0); break;
    case '1': case '2': case '3': case '4': select_vt((unsigned)(key - '1')); break;
    case '0': {
        static int action_pid;
        const char *path=tty_vt_shortcut(vt->tty,(unsigned)key);
        if (!path) { klog("console", "local shortcut", "unbound"); break; }
        if (action_pid > 0 && proc_by_pid(action_pid)) { klog("console", "local shortcut", "already running"); break; }
        action_pid = tty_vt_launch_background(vt->tty,path);
        if (action_pid < 0) {
            char detail[96];
            snprintf(detail,sizeof detail,"%s: %s",path+5,action_pid==-ENOENT_?"not installed":errno_text(action_pid));
            klog("console", "local shortcut", detail);
            output(detail);
        } else {
            char detail[96];
            snprintf(detail,sizeof detail,"%s pid=%d",path,action_pid);
            klog("console", "local shortcut", detail);
        }
        break;
    }
    case '5':
        if (pc_media) end_modal();
        else { modal_job = stop_graphics(); pc_media = 1; dirty = 1; }
        break;
    default:
        if(key>0&&key<INPUT_FN&&(input_routing&INPUT_ROUTE_FN)&&input_owner&&!paused_owner(input_owner)){
            input_key(INPUT_FN|(unsigned)key,1);
            input_key(INPUT_FN|(unsigned)key,0);
        }
        break;
    }
}

static void scroll_by(int up, unsigned lines)
{
    cancel_compose();
    if (vt->overlay) {
        while (lines--) scroll_overlay(up);
    } else {
        history_update(vt);
        if (up) {
            unsigned room = vt->saved_rows - vt->offset;
            vt->offset += lines > room ? room : lines;
        } else vt->offset -= lines > vt->offset ? vt->offset : lines;
        vt->reading = vt->offset != 0;
        dirty = 1;
    }
}

/* The raw-input editor (nano, for example) keeps its existing multitap table.
 * Terminal digits have a long-press gesture instead of occupying a tap slot. */
static char terminal_letter(int key)
{
    return terminal_tap(vt->tap_mode,key,&vt->tap_pos);
}

static void type_digit(int k, int raw)
{
    if (vt->last_key == (unsigned)k && uptime_ms - vt->when < TAP_MS &&
        (raw ? vt->raw_pending != 0 : vt->cursor != 0)) {
        ++vt->tap_pos;
        char c = terminal_letter(k);
        if (raw) vt->raw_pending = c;
        else vt->input[vt->cursor - 1] = c;
    } else {
        if (raw) finish_raw();
        vt->tap_pos = 0;
        char c = terminal_letter(k);
        if (raw) vt->raw_pending = c;
        else {
            if (vt->used == LINE - 1) { vt->input_overflow = 1; cancel_compose(); return; }
            insert(c);
        }
    }
    vt->when = uptime_ms;
    vt->last_key = (unsigned)k;
}

static void press(int k, int held_down)
{
    int accepting = *vt->live ? tty_keypad_reading(vt->tty) : 0;
    int raw = accepting == 2;
    vt->edited_at = uptime_ms;
    dirty = 1;
    if (!raw) vt->raw_pending = 0;
    if (vt->selecting) {
        const unsigned n = sizeof terminal_symbols - 1;
        if (k == VITA_UP || k == VITA_LEFT || k == '4') vt->symbol = (vt->symbol + n - 1) % n;
        else if (k == VITA_DOWN || k == VITA_RIGHT || k == '6') vt->symbol = (vt->symbol + 1) % n;
        else if (k == VITA_OK || k == '5') {
            if (raw) tty_keypad_input(vt->tty, "", terminal_symbols[vt->symbol]);
            else insert(terminal_symbols[vt->symbol]);
            vt->selecting = 0;
        } else if (k == VITA_SOFT_RIGHT || k == '*') vt->selecting = 0;
        return;
    }
    if (held_down) {
        finish_raw();
        cancel_compose();
        if (k == VITA_UP || k == VITA_DOWN) { scroll_by(k == VITA_UP, 1); return; }
        if (k == VITA_SOFT_RIGHT) {
            if (raw) tty_keypad_input(vt->tty, "", 23);  /* ^W */
            else if (!*vt->live || accepting) erase_to_cursor(word_left(vt->cursor));
        } else if (k >= '0' && k <= '9' && !vt->nav && !vt->reading) {
            if (raw) tty_keypad_input(vt->tty, "", (unsigned char)k);
            else if (!*vt->live || accepting) insert((char)k);
        } else if (k == '*') {
            if (!*vt->live || accepting) { vt->symbol = 0; vt->selecting = 1; }
        }
        return;
    }

    if (raw && (vt->nav || vt->ctrl || k < '0' || k > '9')) finish_raw();
    if (k == VITA_SOFT_LEFT) {
        vt->ctrl = !vt->ctrl;
        cancel_compose();
        return;
    }
    int code = ctrl_code(k);
    if (code || vt->ctrl) {
        vt->ctrl = 0;
        if (code == 0x11a) suspend_local();
        else if (code == 0x103) interrupt_local();
        else if (code == 0x104 && accepting) { tty_keypad_input(vt->tty, vt->input, 4); clear_line(); }
        else if (raw && code == 0x11c) raw_bytes("\033[1;5D");
        else if (raw && code == 0x11d) raw_bytes("\033[1;5C");
        else if (raw && code > 0 && code <= 0x11f) tty_keypad_input(vt->tty, "", (unsigned char)code);
        else apply_ctrl(code);
        return;
    }
    if (k == '#') { vt->nav = !vt->nav; cancel_compose(); return; }
    if (vt->nav) {
        switch (k) {
        case '1': case '7':
            if (raw) raw_bytes(k == '1' ? "\033[H" : "\033[F");
            else if (vt->overlay || vt->reading) scroll_by(k == '1', vt->overlay ? vt->view_rows : SCROLLBACK);
            else vt->cursor = k == '1' ? 0 : vt->used;
            cancel_compose();
            return;
        case '3': case '9':
            if (raw) raw_bytes(k == '3' ? "\033[5~" : "\033[6~");
            else scroll_by(k == '3', ROWS);
            return;
        case '0': return;
        }
        k = terminal_nav((unsigned)k);
    }
    if (vt->reading) {
        if (k == VITA_UP || k == VITA_DOWN) scroll_by(k == VITA_UP, 1);
        else if (k == VITA_OK || k == VITA_SOFT_RIGHT) vt->reading = vt->offset = 0;
        return;
    }
    if (*vt->live && !accepting) {
        if (vt->overlay && (k == VITA_UP || k == VITA_DOWN)) scroll_by(k == VITA_UP, 1);
        else if (k == 0x171) stop_live(); /* q from the emulator keyboard */
        return;
    }
    if (k == '0') {
        finish_raw(); cancel_compose();
        if (raw) tty_keypad_input(vt->tty, "", ' ');
        else insert(' ');
        return;
    }
    if (k >= '1' && k <= '9') { type_digit(k, raw); return; }
    cancel_compose();
    if (k == '*') { vt->tap_mode = vt->tap_mode == TAP_UPPER ? TAP_LOWER : TAP_UPPER; return; }
    if (raw) {
        const char *seq = k == VITA_OK ? "\n" : k == VITA_SOFT_RIGHT ? "\177" : k == VITA_DIAL ? "\t" :
            k == VITA_UP ? "\033[A" : k == VITA_DOWN ? "\033[B" :
            k == VITA_RIGHT ? "\033[C" : k == VITA_LEFT ? "\033[D" : NULL;
        if (seq) raw_bytes(seq);
        else if (k >= 0x120 && k <= 0x17e) tty_keypad_input(vt->tty, "", k - 0x100);
        return;
    }
    if (k >= 0x120 && k <= 0x17e) insert((char)(k - 0x100));
    else if (k == VITA_UP || k == VITA_DOWN || k == VITA_LEFT || k == VITA_RIGHT) navigate(k);
    else if (k == VITA_DIAL) complete();
    else if (k == VITA_SOFT_RIGHT && vt->cursor) erase_to_cursor(vt->cursor - 1);
    else if (k == VITA_OK) enter_line(accepting);
}

static int defer_key(int k)
{
    return terminal_defer((unsigned)k,vt->ctrl,vt->nav,0);
}

static void finish_press(void)
{
    if (gesture.key && !gesture.fired) press(gesture.key, uptime_ms - gesture.since >= HOLD_MS);
    gesture.key = 0;
}

static void handle_event(int k, int down)
{
    int active_input = input_owner && !paused_owner(input_owner);
    if (k == 0) { gesture.key = fn_down = fn_once = green_down = 0; return; }
    if (k == CANDIDATE_SOS) {
        if (down) { finish_press(); fn_down = 1; klog("console", "Fn", "pressed"); }
        else fn_down = 0;
        if (active_input && !locked && !pc_media && !power_menu) {
            input_key(k, down);
            raw_down[k] = (unsigned char)down;
        }
        return;
    }
    if (k >= 0 && k < 128 && intercepted[k]) {
        if (!down) intercepted[k] = 0;
        return;
    }
    if (down && (fn_down || fn_once || (green_down && uptime_ms - green_since >= HOLD_MS))) {
        fn_once = 0;
        if (green_down) green_used = 1;
        if (k > 0 && k < 128) intercepted[k] = 1;
        chord(k);
        return;
    }
    if (k == VITA_DIAL) {
        if (down && !green_down) {
            finish_press(); green_down = 1; green_used = 0; green_since = uptime_ms;
        } else if (!down && green_down) {
            green_down = 0;
            if (!green_used && uptime_ms - green_since >= HOLD_MS) fn_once = 1;
            else if (!green_used && !locked && !pc_media && !power_menu && !active_input)
                press(k, 0);
        }
        if (!active_input || locked || power_menu || pc_media) return;
    }
    if (power_menu || locked || pc_media) {
        if (down && power_menu) {
            if (k == VITA_OK && !red_last && !copy_busy()) {
#ifdef PIOS_NOR_BOOT
                if (live_busy()) return;
#endif
                shutdown_pending = 1;
            }
            else if (k == VITA_SOFT_RIGHT) end_modal();
        } else if (down && pc_media && !locked) {
            switch (k) {
            case VITA_OK: case '5': console_action_emit(CONSOLE_PLAY_PAUSE); break;
            case VITA_LEFT: case '4': console_action_emit(CONSOLE_PREVIOUS); break;
            case VITA_RIGHT: case '6': console_action_emit(CONSOLE_NEXT); break;
            case VITA_UP: console_action_emit(CONSOLE_VOLUME_UP); break;
            case VITA_DOWN: console_action_emit(CONSOLE_VOLUME_DOWN); break;
            case VITA_SOFT_RIGHT: end_modal(); break;
            }
        }
        return;
    }
    if (active_input) {
#ifdef PIOS_PAN
        if (k == '#' && !(wm_hash_routing() & INPUT_ROUTE_HASH) &&
            audio_owned_by(wm_owner==input_owner?wm_input_target_pid():input_owner)) {
            if (down) {
                intercepted[(unsigned)'#'] = 1;
                audio_toggle_mute();
            }
            return;
        }
#endif
        if (!(input_routing & INPUT_ROUTE_INTERRUPT) && down && k == 0x103) interrupt_local();
        else if (!(input_routing & INPUT_ROUTE_INTERRUPT) && down && k == 0x11a) suspend_local();
        else {
            input_key(k, down);
            if (k >= 0 && k < 128) raw_down[k] = (unsigned char)down;
        }
        return;
    }
    if (!down) { if (gesture.key == k) finish_press(); return; }
    if (gesture.key && gesture.key != k) finish_press();
    if (defer_key(k)) {
        if (gesture.key != k) {
            gesture.key = k; gesture.since = gesture.repeat = uptime_ms; gesture.fired = 0;
        }
    } else press(k, 0);
}

static void red_short(void)
{
    if (power_menu || pc_media) end_modal();
    else if (vt->selecting && !locked) { vt->selecting = 0; dirty = 1; }
    else if (!locked && (input_routing & INPUT_ROUTE_INTERRUPT) && input_owner && !paused_owner(input_owner)) {
        input_key(INPUT_RED, 1);
        input_key(INPUT_RED, 0);
    } else if (!locked) interrupt_local();
}

static int virtual_key_valid(unsigned key)
{
    switch (key) {
    case VITA_UP: case VITA_DOWN: case VITA_LEFT: case VITA_RIGHT:
    case VITA_OK: case VITA_SOFT_LEFT: case VITA_SOFT_RIGHT: case VITA_DIAL:
    case '*': case '#': return 1;
    default: return key >= '0' && key <= '9';
    }
}

static int virtual_input_ready(void)
{
    /* Only the currently visible graphical input owner receives taps.
       Physical lock, modal power and Fn gestures cannot be bypassed. */
    if (locked || power_menu || pc_media || fn_down || fn_once || green_down || red_last)
        return -EBUSY_;
    if (virtual_action) return -EAGAIN_;
    if (!input_owner || input_owner != fb_owner || paused_owner(input_owner))
        return -ENODEV_;
    for (unsigned i = 0; i < sizeof raw_down; ++i)
        if (raw_down[i]) return -EBUSY_;
    return 0;
}

int console_virtual_tap(unsigned key)
{
    int rc=virtual_input_ready();if(rc<0)return rc;
    if (key==INPUT_RED || ((key&INPUT_FN) && virtual_key_valid(key&~INPUT_FN))) {
        if (input_keys_pending()) return -EAGAIN_;
        virtual_action=key; virtual_owner=input_owner; virtual_tty=vt->tty;
        return 0;
    }
    if (!virtual_key_valid(key)) return -EINVAL_;
    return input_tap(key);
}

int console_virtual_text_target(struct uinput_target *target)
{
    int rc=virtual_input_ready();if(rc<0)return rc;
    if(wm_owner && input_keys_pending())return -EAGAIN_;
    return wm_owner?wm_text_target(target):input_text_target(target);
}

int console_virtual_text(const struct uinput_text *text)
{
    int rc=virtual_input_ready();if(rc<0)return rc;
    if(wm_owner && input_keys_pending())return -EAGAIN_;
    return wm_owner?wm_text(text):input_text(text);
}

void keyboard(void)
{
    int k = 0;
    login_tick(); /* Claim asynchronous login output before accepting a key. */
    static int raw_owner;
    if (raw_owner != input_owner) { memset(raw_down, 0, sizeof raw_down); raw_owner = input_owner; }
    if (input_owner && !paused_owner(input_owner)) input_tick();
    int red = !!red_down();
    static uint64_t previous;
    static uint32_t emulated_held[4];
    static int wake_blocked;
    uint64_t matrix = 0;
    int event = -1, physical_active = red;
    /* Sample before interpreting any red key, Fn chord or matrix key.
       A held key keeps the display awake; a wake gesture consumes its
       complete physical press/release sequence, including simultaneous
       keys. The graphics input queue and remote input remain untouched. */
    if (platform == VITA_BOARD) {
        uint32_t pending = KEYPAD_BASE->int_raw & 0xfff;
        matrix = keypad_pressed(KEYPAD_BASE->key_status);
        if (pending) KEYPAD_BASE->int_clr = pending;
        physical_active |= matrix != 0;
        keylight_activity(physical_active);
    } else {
        event = sys_event(&k);
        if ((event == EVENT_KEYDOWN || event == EVENT_KEYUP) && k > 0 && k < 128) {
            unsigned word = (unsigned)k >> 5, bit = 1u << ((unsigned)k & 31);
            if (event == EVENT_KEYDOWN) emulated_held[word] |= bit;
            else emulated_held[word] &= ~bit;
        }
        physical_active |= event == EVENT_KEYDOWN;
        for (unsigned i = 0; i < sizeof emulated_held / sizeof *emulated_held; ++i)
            physical_active |= emulated_held[i] != 0;
    }
    if (physical_active) {
        if (display_idle_activity()) {
            wake_blocked = 1;
            gesture.key = fn_down = fn_once = green_down = 0;
            vt->ctrl = 0;
            release_game_keys();
            memset(intercepted, 0, sizeof intercepted);
        }
    } else display_idle_tick();
    if (wake_blocked) {
        previous = matrix;
        red_last = red;
        red_armed = 0;
        red_used = 1;
        if (!physical_active) wake_blocked = 0;
        virtual_action=0;
        goto drain_console;
    }
    if (!red && !red_last) red_armed = 1;
    if (copy_busy()) red_armed = 0;
    if (red && !red_last) { red_since = uptime_ms; red_used = 0; }
    if (red && red_armed && !red_used && uptime_ms - red_since >= HOLD_MS) {
        red_used = 1;
        gesture.key = 0;
        console_boot_handoff();
        if (pc_media || power_menu) end_modal();
        if (!locked && wm_owner && wm_owner == input_owner &&
            (input_routing & INPUT_ROUTE_POWER) && !paused_owner(wm_owner)) {
            power_recipient = wm_owner;
            input_key(INPUT_POWER, 1);
        } else {
            modal_job = stop_graphics();
            power_menu = 1; dirty = 1;
        }
    }
    if (!red && power_recipient) {
        if (power_recipient == input_owner && power_recipient == wm_owner)
            input_key(INPUT_POWER, 0);
        power_recipient = 0;
    }
    if (!red && red_last && red_armed && !red_used) red_short();
    red_last = red;
    if (platform == VITA_BOARD)
        keypad_changes(&previous, matrix, sys_data.keytrn[0], CANDIDATE_SOS, handle_event);
    else if (event == EVENT_KEYDOWN || event == EVENT_KEYUP)
        handle_event(k, event == EVENT_KEYDOWN);
    if (gesture.key && uptime_ms - gesture.since >= HOLD_MS &&
        (!gesture.fired || ((gesture.key == VITA_UP || gesture.key == VITA_DOWN) &&
                             uptime_ms - gesture.repeat >= REPEAT_MS))) {
        press(gesture.key, 1);
        gesture.fired = 1; gesture.repeat = uptime_ms;
    }
    if (virtual_action) {
        unsigned action=virtual_action;
        virtual_action=0;
        if (!physical_active && virtual_owner==input_owner && virtual_tty==vt->tty && !virtual_input_ready()) {
            if (action==INPUT_RED) red_short();
            else chord(action&~INPUT_FN);
        }
    }
drain_console: ;
    /* Hidden VTs retain their jobs and drain their output; rendering stays
     * attached only to the selected terminal. No work is allocated at boot. */
    struct console_view *active = vt;
    for (unsigned i = 0; i < LOCAL_VTS; i++) {
        if (!views[i]) continue;
        int saved_dirty = dirty;
        vt = views[i];
        login_tick();
        if (vt->raw_pending && uptime_ms - vt->when >= TAP_MS) finish_raw();
        char background[MSG];
        tty_drain(vt->tty, background, 0);
        if (*background) output(background);
        if (*vt->live) live_tick();
        if (vt != active) dirty = saved_dirty;
    }
    vt = active;
}
void board_off(void) { power_off(); }
