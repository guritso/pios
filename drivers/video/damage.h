#pragma once

/* Half-open physical bounds. LCDC reads pairs of RGB565 pixels per word. */
struct damage { unsigned x, y, right, bottom; };

static void damage_add(struct damage *d, unsigned x, unsigned y, unsigned w, unsigned h)
{
    if (x < d->x) d->x = x & ~1u;
    if (y < d->y) d->y = y;
    if (x + w > d->right) d->right = (x + w + 1) & ~1u;
    if (y + h > d->bottom) d->bottom = y + h;
}

typedef uint32_t damage_word __attribute__((may_alias));

static struct damage damage_bounds(const uint16_t *next, const uint16_t *old,
                                   const struct vita_plane *plane,
                                   const struct vita_plane *prior)
{
    struct damage d = {WIDTH, HEIGHT, 0, 0};
    if (!old) return (struct damage){0, 0, WIDTH, HEIGHT};
    if (next != old) {
        for (unsigned y = 0; y < HEIGHT; ++y) {
            if (!(y & 7)) board_io_checkpoint();
            const uint16_t *a = next + y * WIDTH, *b = old + y * WIDTH;
            unsigned x = 0, end = WIDTH;
            /* Both physical scanout surfaces are word aligned. Skip
             * identical RGB565 pairs without changing exact pixel bounds. */
            if(!(((uintptr_t)a|(uintptr_t)b)&3u)){
                const damage_word *aw=(const void *)a,*bw=(const void *)b;
                while(x+1<end && aw[x/2]==bw[x/2]) x+=2;
            }
            while (x < end && a[x] == b[x]) ++x;
            if (x == end) continue;
            while (a[end - 1] == b[end - 1]) --end;
            damage_add(&d, x, y, end - x, 1);
        }
    }
    /* Include both locations for moves, disappearance and occluded edits.
     * This also keeps the OSD entirely inside the output window. */
    if (plane) damage_add(&d, plane->x, plane->y, plane->w, plane->h);
    if (prior) damage_add(&d, prior->x, prior->y, prior->w, prior->h);
    return d;
}
