/* Small screen-oriented VT parser, independent of PTY transport. */
#ifndef PIOS_TERMINAL_VT_H
#define PIOS_TERMINAL_VT_H
#include <stdint.h>
enum { VT_WIDTH=160, VT_HEIGHT=128, VT_COLS=26, VT_ROWS=10, VT_HISTORY=64 };
struct vt_cell { uint16_t fg, bg; uint8_t ch, attr; };
struct vt_cursor { uint16_t fg, bg; uint8_t x,y,attr,wrap; };
struct vt_page {
    struct vt_cell cells[VT_ROWS][VT_COLS];
    struct vt_cursor cursor,saved;
    uint8_t top,bottom;
};
struct vt {
    struct vt_page main,alt;
    struct vt_cell history[VT_HISTORY][VT_COLS];
    unsigned head,count,view;
    uint16_t fg,bg;
    uint16_t params[16];
    uint32_t unicode;
    uint8_t light,alternate,dirty,visible,autowrap,origin;
    uint8_t state,argc,private_mode,overflow,utfleft;
};
void vt_init(struct vt *, int light);
void vt_feed(struct vt *, const void *bytes, unsigned len);
void vt_render(struct vt *, uint16_t *pixels);
void vt_preview(struct vt *, uint16_t *pixels, char candidate, int chooser);
void vt_scroll(struct vt *, int lines); /* Positive goes back in history. */
void vt_scroll_live(struct vt *);
#endif
