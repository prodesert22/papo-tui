#ifndef PAPO_CALL_GRID_H
#define PAPO_CALL_GRID_H
#include <stdbool.h>
#include <stddef.h>

/* Geometry of the call view's tile grid, in terminal cells. Pure arithmetic:
 * no curses, no state. A tile is a box with a picture area above one label
 * row; columns are one cell apart and rows touch. */
#define CALL_TILE_MIN_WIDTH 16
#define CALL_TILE_MIN_HEIGHT 4

typedef struct {
    int columns, rows;               /* Grid columns and tile rows in total. */
    int tile_width, tile_height;     /* One tile, border included. */
    int visible_rows;                /* Tile rows that fit at once. */
    int x, y;                        /* Offset of the grid inside the area. */
    int picture_width, picture_rows; /* Largest 16:9 picture inside a tile. */
} call_grid_layout;

/* Lays out count tiles in a width x height area. Tiles keep a 16:9 picture
 * when the area allows; when even the smallest tiles do not fit, the grid
 * scrolls by rows. cell_ratio is a cell's height over its width (about 2).
 * False when not even one minimum tile fits. */
bool call_grid_fit(int width, int height, size_t count, double cell_ratio,
                   call_grid_layout *layout);
/* The tile dx tiles and dy rows away from at, kept inside [0, count): moving
 * past the last row stops on the last tile. */
size_t call_grid_move(const call_grid_layout *layout, size_t count, size_t at, int dx, int dy);
/* The first visible tile row that keeps tile at on screen. */
int call_grid_scroll(const call_grid_layout *layout, int first_row, size_t count, size_t at);
/* Index of the tile under cell (y, x) of the area, or SIZE_MAX. */
size_t call_grid_hit(const call_grid_layout *layout, int first_row, size_t count, int y, int x);
/* Where tile index lies in the area; false when it is scrolled out. */
bool call_grid_tile(const call_grid_layout *layout, int first_row, size_t index, int *y, int *x);
/* The size of the frames a screen is shown from, for an area of width x
 * height pixels: the area itself, pixel for pixel, while it is within
 * most_width x most_height, and otherwise the largest size of the area's
 * proportion inside that limit. Frames smaller than the area are enlarged to
 * fill it, and small text does not survive being reduced and enlarged. */
void call_grid_picture(int width, int height, int most_width, int most_height, int *picture_width,
                       int *picture_height);
#endif
