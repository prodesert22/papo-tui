#ifndef PAPO_GRAPHICS_H
#define PAPO_GRAPHICS_H
#include <ncurses.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Bound raster area and encoded payloads, independently of screen geometry.
 * The cache reserves this capacity before dispatching a graphics worker. */
#define GRAPHICS_IMAGE_PIXELS (16U * 1024U * 1024U)
static inline size_t graphics_image_capacity(int width, int height)
{
    if (width < 1 || height < 1 || (size_t)width > GRAPHICS_IMAGE_PIXELS / (size_t)height)
        return 0;
    return (size_t)width * (size_t)height * 8U + 64U * 1024U;
}

typedef enum {
    GRAPHICS_TEXT,
    GRAPHICS_SIXEL,
    GRAPHICS_KITTY,
    GRAPHICS_ITERM2,
    GRAPHICS_CHAFA
} graphics_protocol;
typedef struct {
    graphics_protocol protocol;
    bool supported;
    int cell_width, cell_height;
    bool synchronized;
} graphics_terminal;
/* Chafa cells carry packed RGB (0xRRGGBB), or -1 for transparency.
 * Terminal palette indices never cross the media IPC boundary. */
typedef struct {
    uint32_t character;
    int32_t foreground, background;
} graphics_cell;
typedef struct graphics_image {
    char *data;
    size_t length;
    graphics_protocol protocol;
    uint32_t id;
    uint64_t revision;
    int width, height, cell_width, cell_height;
    int source_width, source_height;
    int columns, rows;
    struct graphics_image *crops;
    size_t crop_count;
    int crop_top, crop_bottom;
} graphics_image;

#define GRAPHICS_PROBE_ID 1347440639U
/* Only the main thread probes, consumes replies or writes the terminal. */
void graphics_terminal_probe(void);
typedef enum {
    GRAPHICS_CAPABILITY_UNKNOWN,
    GRAPHICS_CAPABILITY_AVAILABLE,
    GRAPHICS_CAPABILITY_MISSING
} graphics_capability;
/* Whether the terminal offers Kitty, Sixel or iTerm2 graphics. Missing means
 * a Linux console or dumb terminal, or a terminal that answered the probe
 * without any of them; the answer then stays for the process and withdraws
 * the Normal mode. Unknown while the terminal has not answered. */
graphics_capability graphics_terminal_capability(void);
int graphics_terminal_input(uint32_t *key);
graphics_terminal graphics_terminal_get(void);
/* A fixed picture size (avatars, emojis), chosen in pixels for text cells
 * about 17 pixels tall. macOS terminals count the pixels of a Retina screen,
 * twice as many per cell, so there the size grows with the cell and keeps its
 * place beside the text; elsewhere it is returned as is. */
int graphics_scale_pixels(int pixels, int cell_height);
bool graphics_terminal_reply(graphics_terminal *terminal, const char *reply);
/* Borrow RGB888 pixels; return owned output. A worker uses a terminal snapshot,
 * independent library contexts and no terminal, environment or network I/O. */
bool graphics_image_encode(const unsigned char *pixels, int width, int height,
                           graphics_terminal terminal, graphics_image *image);
uint32_t graphics_image_next_id(void);
bool graphics_image_encode_id(const unsigned char *pixels, int width, int height,
                              graphics_terminal terminal, uint32_t id, graphics_image *image);
bool graphics_image_encode_region_id(const unsigned char *pixels, int width, int height, int top,
                                     int bottom, int left, int right, graphics_terminal terminal,
                                     uint32_t id, graphics_image *image);
/* Unassociated RGBA8888 for terminals that composite alpha themselves (Kitty,
 * iTerm2); false for other protocols, which need pixels blended into RGB. The
 * crop and preview arguments follow the region and preview encoders. */
bool graphics_image_encode_rgba(const unsigned char *rgba, int width, int height, int top,
                                int bottom, int left, int right, bool preview,
                                graphics_terminal terminal, uint32_t id, graphics_image *image);
/* Pre-encode the small inline preview crops in the worker. */
bool graphics_image_encode_preview(const unsigned char *pixels, int width, int height,
                                   graphics_terminal terminal, uint32_t id, graphics_image *image);
const graphics_image *graphics_image_crop(const graphics_image *image, int top, int bottom);
size_t graphics_image_bytes(const graphics_image *image);
void graphics_frame_begin(void);
/* A terminal resize/full layout rebuild can discard graphics independently
 * of curses' cell cache. Retain ownership, but force one fresh presentation. */
void graphics_frame_invalidate(void);
/* Suppress existing placements intersecting a floating window, before its icons. */
void graphics_frame_occlude(int y, int x, int rows, int columns);
void graphics_image_place_id(const graphics_image *image, uint32_t placement_id, int y, int x,
                             int top, int bottom);
void graphics_image_place(const graphics_image *image, int y, int x, int top, int bottom);
/* Kitty scales the source raster to its display cell rectangle. */
void graphics_image_place_scaled(const graphics_image *image, int y, int x);
void graphics_image_place_scaled_id(const graphics_image *image, uint32_t placement_id, int y,
                                    int x);
/* Prepare after window composition, before doupdate; flush afterwards. */
/* Stable occurrence ID allows one encoded image at multiple locations. */
void graphics_frame_prepare(void);
void graphics_frame_flush(void);
void graphics_update_begin(void);
void graphics_update_end(void);
void graphics_image_free(graphics_image *image);
/* Delete only this application's Kitty IDs and erase its iTerm2 image cells.
 * Call when disposing of media; normal redraws retain existing placements. */
void graphics_images_clear(void);
#endif
