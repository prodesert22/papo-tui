#include "ui/components/call_grid.h"
#include <assert.h>
#include <stdint.h>

static void fits_inside(const call_grid_layout *g, int width, int height)
{
    int shown = g->rows < g->visible_rows ? g->rows : g->visible_rows;
    assert(g->columns >= 1 && g->tile_width >= CALL_TILE_MIN_WIDTH &&
           g->tile_height >= CALL_TILE_MIN_HEIGHT);
    assert(g->x >= 0 && g->y >= 0);
    assert(g->x + g->columns * g->tile_width + (g->columns - 1) <= width);
    assert(g->y + shown * g->tile_height <= height);
    assert(g->picture_width >= 1 && g->picture_width <= g->tile_width - 2);
    assert(g->picture_rows >= 1 && g->picture_rows <= g->tile_height - 3);
}

int main(void)
{
    call_grid_layout g;
    assert(!call_grid_fit(10, 20, 1, 2.0, &g));
    assert(!call_grid_fit(80, 3, 1, 2.0, &g));
    assert(!call_grid_fit(80, 20, 0, 2.0, &g));

    /* One member gets one tile, centered, shaped like a 16:9 picture. */
    assert(call_grid_fit(78, 20, 1, 2.0, &g));
    fits_inside(&g, 78, 20);
    assert(g.columns == 1 && g.rows == 1 && g.visible_rows == 1);
    assert(g.tile_width < 78 && g.x > 0);
    /* 16:9 in pixels with cells twice as tall as wide is about 32:9 in cells. */
    assert(g.picture_width >= 3 * g.picture_rows && g.picture_width <= 4 * g.picture_rows);

    /* Four members on a wide area sit side by side in two rows or one. */
    assert(call_grid_fit(120, 30, 4, 2.0, &g));
    fits_inside(&g, 120, 30);
    assert(g.columns * g.rows >= 4 && g.visible_rows == g.rows);

    /* An 80x24 terminal shows six members at once, in two rows of three. */
    assert(call_grid_fit(51, 8, 6, 2.0, &g));
    fits_inside(&g, 51, 8);
    assert(g.columns == 3 && g.rows == 2 && g.visible_rows == 2);

    /* 25 members in the history of an 80x24 terminal do not fit: scroll. */
    assert(call_grid_fit(51, 8, 25, 2.0, &g));
    fits_inside(&g, 51, 8);
    assert(g.columns == 3 && g.rows == 9 && g.visible_rows == 2 && g.y == 0);

    /* A narrow area keeps one column of minimum tiles. */
    assert(call_grid_fit(CALL_TILE_MIN_WIDTH, 30, 3, 2.0, &g));
    fits_inside(&g, CALL_TILE_MIN_WIDTH, 30);
    assert(g.columns == 1 && g.rows == 3);

    /* An unknown cell shape falls back to twice as tall as wide. */
    call_grid_layout fallback;
    assert(call_grid_fit(78, 20, 1, 0, &fallback) && call_grid_fit(78, 20, 1, 2.0, &g));
    assert(fallback.tile_width == g.tile_width && fallback.tile_height == g.tile_height);

    /* Moving: within a row, across rows, and stopping at the ends. */
    call_grid_layout grid = {
        .columns = 3, .rows = 3, .visible_rows = 2, .tile_width = 16, .tile_height = 5};
    assert(call_grid_move(&grid, 7, 0, -1, 0) == 0);
    assert(call_grid_move(&grid, 7, 0, 1, 0) == 1);
    assert(call_grid_move(&grid, 7, 1, 0, 1) == 4);
    assert(call_grid_move(&grid, 7, 4, 0, 1) == 6);  /* No tile below: the last one. */
    assert(call_grid_move(&grid, 7, 1, 0, -1) == 1); /* Up from the first row stays. */
    assert(call_grid_move(&grid, 7, 6, 1, 0) == 6);
    assert(call_grid_move(&grid, 7, 40, 0, 0) == 6);
    assert(call_grid_move(&grid, 0, 3, 1, 0) == 0);

    /* Scrolling keeps the selected tile's row on screen. */
    assert(call_grid_scroll(&grid, 0, 7, 0) == 0);
    assert(call_grid_scroll(&grid, 0, 7, 6) == 1);
    assert(call_grid_scroll(&grid, 1, 7, 0) == 0);
    assert(call_grid_scroll(&grid, 5, 7, 4) == 1); /* Never past the last full page. */

    /* Positions and clicks agree; gaps and scrolled-out rows hit nothing. */
    int y, x;
    assert(call_grid_tile(&grid, 0, 4, &y, &x) && y == 5 && x == 17);
    assert(!call_grid_tile(&grid, 0, 6, &y, &x));
    assert(call_grid_tile(&grid, 1, 6, &y, &x) && y == 5 && x == 0);
    assert(call_grid_hit(&grid, 0, 7, 0, 0) == 0);
    assert(call_grid_hit(&grid, 0, 7, 6, 18) == 4);
    assert(call_grid_hit(&grid, 0, 7, 0, 16) == SIZE_MAX); /* The gap between columns. */
    assert(call_grid_hit(&grid, 1, 7, 5, 20) == SIZE_MAX); /* Past the last tile. */
    assert(call_grid_hit(&grid, 0, 7, 10, 0) == SIZE_MAX); /* Below the visible rows. */
    assert(call_grid_hit(&grid, 0, 7, -1, 0) == SIZE_MAX);

    /* A screen's frames: the area's own pixels while they fit the limit, so
     * nothing is reduced only to be enlarged again; odd sizes included. */
    int w, h;
    call_grid_picture(1501, 799, 1920, 1080, &w, &h);
    assert(w == 1501 && h == 799);
    call_grid_picture(1920, 1080, 1920, 1080, &w, &h);
    assert(w == 1920 && h == 1080);
    /* Past the limit, the area's proportion inside it. */
    call_grid_picture(3840, 1600, 1920, 1080, &w, &h);
    assert(w == 1920 && h == 800);
    call_grid_picture(1000, 2400, 1920, 1080, &w, &h);
    assert(w == 450 && h == 1080);
    call_grid_picture(1600, 900, 640, 360, &w, &h);
    assert(w == 640 && h == 360);
    /* Never nothing. */
    call_grid_picture(0, -3, 640, 360, &w, &h);
    assert(w == 1 && h == 1);
    call_grid_picture(100000, 1, 640, 360, &w, &h);
    assert(w == 640 && h == 1);
    return 0;
}
