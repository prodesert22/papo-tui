#include "ui/components/call_grid.h"
#include <stdint.h>

/* A tile's border takes two columns and two rows; the label takes a row. */
#define FRAME_COLUMNS 2
#define FRAME_ROWS 3

static int picture_rows_for(int columns, double ratio)
{
    /* 16:9 in pixels is 16 columns by 9 * (cell width / cell height) rows. */
    int rows = (int)((double)columns * 9.0 / 16.0 / ratio + 0.5);
    return rows < 1 ? 1 : rows;
}
static int picture_columns_for(int rows, double ratio)
{
    return (int)((double)rows * ratio * 16.0 / 9.0 + 0.5);
}
static void fill_picture(call_grid_layout *g, double ratio)
{
    int columns = g->tile_width - FRAME_COLUMNS, rows = g->tile_height - FRAME_ROWS;
    int width = picture_columns_for(rows, ratio);
    if (width > columns)
        width = columns;
    int height = picture_rows_for(width, ratio);
    if (height > rows)
        height = rows;
    g->picture_width = width < 1 ? 1 : width;
    g->picture_rows = height < 1 ? 1 : height;
}
bool call_grid_fit(int width, int height, size_t count, double cell_ratio, call_grid_layout *layout)
{
    if (!layout)
        return false;
    *layout = (call_grid_layout){0};
    if (cell_ratio < 0.5 || cell_ratio > 4.0)
        cell_ratio = 2.0;
    if (width < CALL_TILE_MIN_WIDTH || height < CALL_TILE_MIN_HEIGHT || !count ||
        count > (size_t)INT32_MAX)
        return false;
    int n = (int)count, best_picture = -1;
    call_grid_layout best = {0};
    for (int columns = 1; columns <= n; ++columns) {
        int tile_width = (width - (columns - 1)) / columns;
        if (tile_width < CALL_TILE_MIN_WIDTH)
            break;
        int rows = (n + columns - 1) / columns;
        int available = height / rows;
        int ideal = picture_rows_for(tile_width - FRAME_COLUMNS, cell_ratio) + FRAME_ROWS;
        int tile_height = available < ideal ? available : ideal;
        if (tile_height < CALL_TILE_MIN_HEIGHT)
            continue;
        /* A short tile does not need the full width: keep the 16:9 shape. */
        int snug = picture_columns_for(tile_height - FRAME_ROWS, cell_ratio) + FRAME_COLUMNS;
        if (snug < CALL_TILE_MIN_WIDTH)
            snug = CALL_TILE_MIN_WIDTH;
        if (tile_width > snug)
            tile_width = snug;
        call_grid_layout candidate = {.columns = columns,
                                      .rows = rows,
                                      .tile_width = tile_width,
                                      .tile_height = tile_height,
                                      .visible_rows = rows};
        fill_picture(&candidate, cell_ratio);
        /* The larger picture wins; on a tie, fewer columns read better. */
        if (candidate.picture_width > best_picture) {
            best_picture = candidate.picture_width;
            best = candidate;
        }
    }
    if (best_picture < 0) {
        /* Too many for the area: the smallest tiles, scrolled by rows. */
        int columns = (width + 1) / (CALL_TILE_MIN_WIDTH + 1);
        if (columns < 1)
            columns = 1;
        if (columns > n)
            columns = n;
        best = (call_grid_layout){.columns = columns,
                                  .rows = (n + columns - 1) / columns,
                                  .tile_width = (width - (columns - 1)) / columns,
                                  .tile_height = CALL_TILE_MIN_HEIGHT};
        best.visible_rows = height / best.tile_height;
        if (best.visible_rows < 1)
            best.visible_rows = 1;
        fill_picture(&best, cell_ratio);
    }
    int shown = best.rows < best.visible_rows ? best.rows : best.visible_rows;
    int grid_width = best.columns * best.tile_width + (best.columns - 1);
    best.x = (width - grid_width) / 2;
    best.y = best.rows <= best.visible_rows ? (height - shown * best.tile_height) / 2 : 0;
    *layout = best;
    return true;
}
size_t call_grid_move(const call_grid_layout *g, size_t count, size_t at, int dx, int dy)
{
    if (!g || !count || g->columns < 1)
        return 0;
    if (at >= count)
        at = count - 1;
    long target = (long)at + dx + (long)dy * g->columns;
    if (dy && (target < 0 || target >= (long)count)) {
        /* Up from the first row or down from the last keeps the column when a
         * row exists there, else stops at the nearest end. */
        target = target < 0 ? (long)at : (long)count - 1;
    }
    if (target < 0)
        target = 0;
    if (target >= (long)count)
        target = (long)count - 1;
    return (size_t)target;
}
int call_grid_scroll(const call_grid_layout *g, int first_row, size_t count, size_t at)
{
    if (!g || g->columns < 1 || g->visible_rows < 1 || !count)
        return 0;
    if (at >= count)
        at = count - 1;
    int row = (int)(at / (size_t)g->columns);
    if (row < first_row)
        first_row = row;
    if (row >= first_row + g->visible_rows)
        first_row = row - g->visible_rows + 1;
    int last = g->rows - g->visible_rows;
    if (first_row > last)
        first_row = last;
    return first_row < 0 ? 0 : first_row;
}
bool call_grid_tile(const call_grid_layout *g, int first_row, size_t index, int *y, int *x)
{
    if (!g || g->columns < 1)
        return false;
    int row = (int)(index / (size_t)g->columns) - first_row,
        column = (int)(index % (size_t)g->columns);
    if (row < 0 || row >= g->visible_rows || row >= g->rows)
        return false;
    *y = g->y + row * g->tile_height;
    *x = g->x + column * (g->tile_width + 1);
    return true;
}
size_t call_grid_hit(const call_grid_layout *g, int first_row, size_t count, int y, int x)
{
    if (!g || g->columns < 1 || g->tile_height < 1)
        return SIZE_MAX;
    int row = y - g->y, column = x - g->x;
    if (row < 0 || column < 0)
        return SIZE_MAX;
    int tile_row = row / g->tile_height, tile_column = column / (g->tile_width + 1);
    /* The gap between two columns belongs to neither. */
    if (tile_row >= g->visible_rows || tile_column >= g->columns ||
        column % (g->tile_width + 1) >= g->tile_width)
        return SIZE_MAX;
    size_t index = (size_t)(first_row + tile_row) * (size_t)g->columns + (size_t)tile_column;
    return index < count ? index : SIZE_MAX;
}
void call_grid_picture(int width, int height, int most_width, int most_height, int *picture_width,
                       int *picture_height)
{
    width = width < 1 ? 1 : width;
    height = height < 1 ? 1 : height;
    most_width = most_width < 1 ? 1 : most_width;
    most_height = most_height < 1 ? 1 : most_height;
    if (width > most_width || height > most_height) {
        double scale = (double)most_width / width;
        if ((double)most_height / height < scale)
            scale = (double)most_height / height;
        width = (int)(width * scale);
        height = (int)(height * scale);
    }
    *picture_width = width < 1 ? 1 : width;
    *picture_height = height < 1 ? 1 : height;
}
