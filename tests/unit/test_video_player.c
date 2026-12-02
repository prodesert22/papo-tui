#define _POSIX_C_SOURCE 200809L
#include "ui/media/image_decode.h"
#include "ui/media/media_backend.h"
#include <assert.h>
#include <glib.h>
#include <gmodule.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The upright picture ffmpeg makes of the clip, which turns it by its display rotation. */
typedef struct {
    int width, height;
    unsigned char *rgb;
} picture;
static picture read_ppm(const char *path)
{
    picture p = {0};
    FILE *file = fopen(path, "rb");
    int maximum = 0;
    assert(file && fscanf(file, "P6 %d %d %d", &p.width, &p.height, &maximum) == 3 &&
           maximum == 255 && p.width > 0 && p.height > 0 && fgetc(file) != EOF);
    size_t bytes = (size_t)p.width * (size_t)p.height * 3;
    p.rgb = malloc(bytes);
    assert(p.rgb && fread(p.rgb, 1, bytes, file) == bytes);
    fclose(file);
    return p;
}
/* Names the colour of a pixel: R, G, B, W, or K for anything else, such as black. */
static char colour(const unsigned char *rgb, int width, int x, int y)
{
    const unsigned char *at = rgb + ((size_t)y * (size_t)width + (size_t)x) * 3;
    bool r = at[0] >= 170, g = at[1] >= 170, b = at[2] >= 170;
    bool r_low = at[0] <= 90, g_low = at[1] <= 90, b_low = at[2] <= 90;
    if (r && g && b)
        return 'W';
    if (r && g_low && b_low)
        return 'R';
    if (g && r_low && b_low)
        return 'G';
    if (b && r_low && g_low)
        return 'B';
    return 'K';
}
/* The colours at the middle of the four quadrants, top left to bottom right. */
static void quadrants(const unsigned char *rgb, int width, int height, char out[5])
{
    out[0] = colour(rgb, width, width / 4, height / 4);
    out[1] = colour(rgb, width, width * 3 / 4, height / 4);
    out[2] = colour(rgb, width, width / 4, height * 3 / 4);
    out[3] = colour(rgb, width, width * 3 / 4, height * 3 / 4);
    out[4] = 0;
}
/* Plays the clip as the viewer does and checks what it shows against the reference. */
static void check(const video_player_api *api, const char *clip, const char *reference)
{
    picture upright = read_ppm(reference);
    void *player = api->open(clip, false);
    assert(player);
    video_controls controls = {0};
    video_info info = {0};
    gint64 deadline = g_get_monotonic_time() + 20 * G_TIME_SPAN_SECOND;
    while (!(info.width == upright.width && info.height == upright.height) &&
           g_get_monotonic_time() < deadline) {
        api->update(player, &controls, &info);
        assert(!info.invalid);
        /* A size other than the upright one would draw the video on its side. */
        if ((info.width || info.height) &&
            (info.width != upright.width || info.height != upright.height))
            fprintf(stderr, "%s: reports %dx%d, expected %dx%d\n", clip, info.width, info.height,
                    upright.width, upright.height);
        assert((!info.width && !info.height) ||
               (info.width == upright.width && info.height == upright.height));
        g_usleep(10 * G_TIME_SPAN_MILLISECOND);
    }
    assert(info.width == upright.width && info.height == upright.height);
    size_t bytes = (size_t)upright.width * (size_t)upright.height * 3 + IMAGE_PIXEL_PADDING;
    unsigned char *frame = calloc(1, bytes);
    assert(frame);
    char expected[5], shown[5] = "KKKK";
    quadrants(upright.rgb, upright.width, upright.height, expected);
    assert(strchr(expected, 'K') == NULL);
    /* The first frame can still be blank: wait for the picture, then compare it. */
    while (g_get_monotonic_time() < deadline && !strcmp(shown, "KKKK")) {
        api->update(player, &controls, &info);
        assert(info.width == upright.width && info.height == upright.height);
        assert(api->render(player, frame, upright.width, upright.height));
        quadrants(frame, upright.width, upright.height, shown);
        if (!strcmp(shown, "KKKK"))
            g_usleep(10 * G_TIME_SPAN_MILLISECOND);
    }
    if (strcmp(shown, expected))
        fprintf(stderr, "%s: shows %s, expected %s\n", clip, shown, expected);
    assert(!strcmp(shown, expected));
    api->close(player);
    free(frame);
    free(upright.rgb);
}
int main(int argc, char **argv)
{
    /* The module, then pairs of a clip and the upright picture it must show. */
    assert(argc >= 4 && argc % 2 == 0);
    GModule *module = g_module_open(argv[1], G_MODULE_BIND_LOCAL);
    gpointer symbol = NULL;
    assert(module && g_module_symbol(module, "papo_video_backend", &symbol));
    video_player_entry entry = NULL;
    memcpy(&entry, &symbol, sizeof(entry));
    const video_player_api *api = entry(PAPO_MEDIA_BACKEND_ABI, sizeof(video_player_api));
    assert(api && api->open && api->close && api->update && api->render);
    for (int i = 2; i + 1 < argc; i += 2)
        check(api, argv[i], argv[i + 1]);
    g_module_close(module);
    puts("video player turns videos upright by their display rotation");
    return 0;
}
