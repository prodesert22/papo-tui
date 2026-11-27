#ifndef PAPO_KITTY_ENCODE_H
#define PAPO_KITTY_ENCODE_H
#include "ui/media/graphics.h"

/* The Kitty transmission of a raster: zlib and base64, in protocol chunks.
 * out holds the raster's size, cells and identifier; its data is set. channels
 * is 3 (RGB888) or 4 (unassociated RGBA8888). Compressing pixels reads nothing
 * of their source, so the application does it itself for pictures it already
 * holds decoded, without a trip to the media process. */
bool graphics_kitty_compress(const unsigned char *pixels, int channels, graphics_image *out);
#endif
