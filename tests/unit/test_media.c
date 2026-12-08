#define _POSIX_C_SOURCE 200809L
#include "../support/test_locale.h"
#include "config/app_mode.h"
#include "ui/input/text.h"
#include "ui/media/graphics.h"
#include "ui/media/media_layout.h"
#include "ui/media/message_blocks.h"
#include "ui/media/sixel.h"
#include <assert.h>
#include <gio/gio.h>
#include <libavutil/base64.h>
#include <locale.h>
#include <sixel.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static void cards(void)
{
    json_error_t error;
    json_t *m =
        json_loads("{\"id\":\"00000000-0000-4000-8000-000000000001\",\"content\":null,\"embeds\":[{"
                   "\"id\":\"00000000-0000-4000-8000-000000000002\",\"title\":\"Title\\u001b[31m\","
                   "\"description\":\"A long description with Unicode café and "
                   "界\",\"color\":\"#abcdef\",\"fields\":[{\"name\":\"First\",\"value\":\"Value "
                   "one\",\"inline\":true},{\"name\":\"Second\",\"value\":\"Value "
                   "two\",\"inline\":true},{\"name\":\"Third\",\"value\":\"Value "
                   "three\",\"inline\":true}],\"footer\":{\"text\":\"Footer\"},\"image\":{\"mime_"
                   "type\":\"image/png\"}}]}",
                   0, &error);
    assert(m);
    message_blocks wide, narrow;
    assert(message_blocks_build(&wide, m, "Author", "Reply", 80, false));
    assert(message_blocks_build(&narrow, m, "Author", "Reply", 24, false));
    bool columns = false, unavailable = false, title = false, footer = false;
    for (size_t i = 0; i < wide.count; ++i) {
        columns |= wide.rows[i].count == 3;
        for (int j = 0; j < wide.rows[i].count; ++j) {
            message_segment *s = &wide.rows[i].segments[j];
            assert(!strchr(s->text, '\033'));
            assert(!strstr(s->text, "Sem conteúdo textual"));
            assert(!strstr(s->text, "Rodapé:"));
            unavailable |= strstr(s->text, "indisponível no backend") != NULL;
            title |= s->bold && strstr(s->text, "Title") != NULL;
            footer |= s->muted && !s->bold && !strcmp(s->text, "Footer");
        }
    }
    /* Without a thumbnail, image_data is the image: it is shown, not called unavailable. */
    assert(columns && title && footer && !unavailable);
    assert(wide.media_count == 1 && !strcmp(wide.media[0].role, "image") &&
           wide.media[0].kind == AUTH_MEDIA_EMBED);
    for (size_t i = 0; i < narrow.count; ++i)
        if (!narrow.rows[i].header)
            assert(narrow.rows[i].count <= 1);
    assert(narrow.count > wide.count);
    message_blocks_free(&wide);
    message_blocks_free(&narrow);
    json_decref(m);
    /* With both, image_data is the thumbnail and the image cannot be read. */
    m = json_loads("{\"id\":\"00000000-0000-4000-8000-000000000001\",\"embeds\":[{\"id\":"
                   "\"00000000-0000-4000-8000-000000000002\",\"title\":\"Both\",\"thumbnail\":"
                   "{\"mime_type\":\"image/png\"},\"image\":{\"mime_type\":\"image/png\"}}]}",
                   0, &error);
    assert(m);
    assert(message_blocks_build(&wide, m, "Author", "", 80, false));
    unavailable = false;
    for (size_t i = 0; i < wide.count; ++i)
        for (int j = 0; j < wide.rows[i].count; ++j)
            unavailable |= strstr(wide.rows[i].segments[j].text, "indisponível no backend") != NULL;
    assert(unavailable);
    for (size_t i = 0; i < wide.media_count; ++i)
        assert(strcmp(wide.media[i].role, "image"));
    message_blocks_free(&wide);
    json_decref(m);
}
static void embed_layout(void)
{
    json_error_t error;
    json_t *m =
        json_loads("{\"id\":\"00000000-0000-4000-8000-000000000001\",\"content\":\"\",\"embeds\":[{"
                   "\"id\":\"00000000-0000-4000-8000-000000000002\",\"source_type\":\"custom\","
                   "\"color\":\"#00b0f4\",\"author\":{\"name\":\"Info\",\"media\":{\"mime_type\":"
                   "\"image/png\"}},\"thumbnail\":{\"mime_type\":\"image/"
                   "png\"},\"fields\":[{\"name\":\"Full field\",\"value\":\"Full "
                   "value\"},{\"name\":\"First\",\"value\":\"One\",\"inline\":true},{\"name\":"
                   "\"Second\",\"value\":\"Two\",\"inline\":true},{\"name\":\"Third\",\"value\":"
                   "\"Three\",\"inline\":true},{\"name\":\"Fourth\",\"value\":\"Four\",\"inline\":"
                   "true}],\"footer\":{\"text\":\"Example Footer\"}}]}",
                   0, &error);
    assert(m);
    message_blocks b;
    assert(message_blocks_build(&b, m, "User", "", 120, true));
    assert(b.media_count == 2);
    assert(!b.media[0].full_width && !b.media[1].full_width);
    bool simultaneous = false, author = false;
    size_t group_row = 0, fourth_row = 0;
    for (size_t r = 0; r < b.count; ++r) {
        message_row *row = &b.rows[r];
        if (row->card)
            assert(row->card_width == 76 && row->color == 0x100b0f4U);
        simultaneous |= row->media_count == 2;
        for (int k = 0; k < row->media_count; ++k) {
            message_media_region *region = &row->media[k];
            assert(region->x >= 2 && region->x + region->width <= row->card_width - 2);
            for (int s = 0; s < row->count; ++s) {
                message_segment *segment = &row->segments[s];
                assert(segment->x + segment->width <= region->x ||
                       segment->x >= region->x + region->width);
            }
        }
        for (int k = 0; k < row->count; ++k) {
            message_segment *s = &row->segments[k];
            assert(strcmp(s->text, "Embed") && !strstr(s->text, "Sem conteúdo textual"));
            author |= !strcmp(s->text, "Info") && s->muted && !s->bold && s->x == 7;
            if (!strcmp(s->text, "One")) {
                group_row = r;
                assert(row->count == 3);
            }
            if (!strcmp(s->text, "Four")) {
                fourth_row = r;
                assert(row->count == 1);
            }
        }
    }
    assert(simultaneous && author && group_row && fourth_row > group_row);
    message_blocks_free(&b);
    assert(message_blocks_build(&b, m, "User", "", 24, false));
    for (size_t r = 0; r < b.count; ++r)
        if (!b.rows[r].header)
            assert(b.rows[r].count <= 1);
    message_blocks_free(&b);
    json_decref(m);
}
static void protocol(void)
{
    sixel_terminal t = {0};
    assert(sixel_terminal_reply(&t, "\033[?62;4;22c") && t.supported);
    assert(sixel_terminal_reply(&t, "\033[6;16;8t") && t.cell_width == 8 && t.cell_height == 16);
    assert(!sixel_terminal_reply(&t, "\033[6;-1;8t"));
    assert(!sixel_terminal_reply(&t, "\033[?62;4cINJECT"));
    assert(sixel_terminal_reply(&t, "\033[?4;22c") && !t.supported);
    unsigned char pixels[12 * 12 * 3];
    for (size_t i = 0; i < sizeof(pixels); i += 3) {
        pixels[i] = 255;
        pixels[i + 1] = pixels[i + 2] = 0;
    }
    sixel_image image;
    assert(sixel_image_encode(pixels, 12, 12, &image));
    assert(image.length > 10 && !memcmp(image.data, "\033P", 2));
    unsigned char *decoded = NULL, *palette = NULL;
    int w = 0, h = 0, colors = 0;
    assert(SIXEL_SUCCEEDED(sixel_decode_raw((unsigned char *)image.data, (int)image.length,
                                            &decoded, &w, &h, &palette, &colors, NULL)));
    assert(w == 12 && h == 12 && colors > 0);
    unsigned color = decoded[0];
    assert(color < (unsigned)colors && palette[color * 3] > 240 && palette[color * 3 + 1] < 16 &&
           palette[color * 3 + 2] < 16);
    free(decoded);
    free(palette);
    sixel_image_free(&image);
    assert(!sixel_image_encode(pixels, 100000, 100000, &image));
}
static void graphics_protocols(void)
{
    graphics_terminal t = {0};
    char reply[80];
    snprintf(reply, sizeof(reply), "\033_Gi=%u;OK\033\\", GRAPHICS_PROBE_ID);
    assert(graphics_terminal_reply(&t, reply) && t.protocol == GRAPHICS_KITTY);
    assert(graphics_terminal_reply(&t, "\033[?62;4;22c") && t.protocol == GRAPHICS_KITTY);
    assert(graphics_terminal_reply(&t, "\033[6;6;4t") && t.cell_width == 4 && t.cell_height == 6);
    assert(!graphics_terminal_reply(&t, "\033_Gi=1;OK\033\\"));
    assert(!graphics_terminal_reply(&t, "\033[6;129;4t"));
    assert(graphics_terminal_reply(&t, "\033[?2026;2$y") && t.synchronized);
    assert(graphics_terminal_reply(&t, "\033[?2026;0$y") && !t.synchronized);
    unsigned char pixels[12 * 12 * 3];
    for (size_t i = 0; i < sizeof(pixels); i += 3) {
        pixels[i] = 255;
        pixels[i + 1] = pixels[i + 2] = 0;
    }
    graphics_image image;
    assert(graphics_image_encode(pixels, 12, 12, t, &image));
    assert(image.protocol == GRAPHICS_KITTY && image.id && image.columns == 3 && image.rows == 2);
    char *encoded = calloc(image.length + 1, 1);
    assert(encoded);
    memcpy(encoded, image.data, image.length);
    assert(strstr(encoded, "a=t,f=24,s=12,v=12,c=3,r=2,i="));
    assert(strstr(encoded, ",o=z,m=1,q=2,C=1;"));
    assert(strstr(encoded, "q=2,C=1"));
    char payload[2048] = "";
    size_t used = 0;
    for (char *p = encoded; (p = strstr(p, "\033_Gm="));) {
        p += 7;
        char *end = strstr(p, "\033\\");
        assert(end);
        size_t length = (size_t)(end - p);
        assert(length < sizeof(payload) - used);
        memcpy(payload + used, p, length);
        used += length;
        p = end + 2;
    }
    unsigned char compressed[2048], rgb[12 * 12 * 3];
    int compressed_size = av_base64_decode(compressed, payload, sizeof(compressed));
    assert(compressed_size > 0);
    GZlibDecompressor *codec = g_zlib_decompressor_new(G_ZLIB_COMPRESSOR_FORMAT_ZLIB);
    gsize consumed = 0, written = 0;
    assert(g_converter_convert(G_CONVERTER(codec), compressed, (size_t)compressed_size, rgb,
                               sizeof(rgb), G_CONVERTER_INPUT_AT_END, &consumed, &written,
                               NULL) == G_CONVERTER_FINISHED);
    g_object_unref(codec);
    assert(consumed == (size_t)compressed_size && written == sizeof(rgb));
    assert(!memcmp(rgb, pixels, sizeof(rgb)));
    free(encoded);
    graphics_image_free(&image);
    t.protocol = GRAPHICS_ITERM2;
    assert(graphics_image_encode(pixels, 12, 12, t, &image));
    assert(image.protocol == GRAPHICS_ITERM2 &&
           !memcmp(image.data, "\033]1337;File=inline=1;", 21));
    assert(image.data[image.length - 1] == '\a');
    graphics_image_free(&image);
    assert(!graphics_image_encode(pixels, 100000, 100000, t, &image));
}
static void rectangular_crop(void)
{
    unsigned char pixels[12 * 12 * 3];
    for (int y = 0; y < 12; ++y)
        for (int x = 0; x < 12; ++x) {
            size_t at = (size_t)(y * 12 + x) * 3;
            pixels[at] = (unsigned char)(x * 20);
            pixels[at + 1] = (unsigned char)(y * 20);
            pixels[at + 2] = 17;
        }
    graphics_terminal t = {.protocol = GRAPHICS_KITTY, .cell_width = 4, .cell_height = 6};
    graphics_image image = {0};
    assert(graphics_image_encode_region_id(pixels, 12, 12, 2, 3, 4, 5, t, 42, &image));
    assert(image.width == 3 && image.height == 7);
    char encoded[4096] = {0}, payload[2048] = {0};
    assert(image.length < sizeof(encoded));
    memcpy(encoded, image.data, image.length);
    size_t used = 0;
    for (char *p = encoded; (p = strstr(p, "\033_Gm="));) {
        p += 7;
        char *end = strstr(p, "\033\\");
        assert(end && (size_t)(end - p) < sizeof(payload) - used);
        memcpy(payload + used, p, (size_t)(end - p));
        used += (size_t)(end - p);
        p = end + 2;
    }
    int raster_width = 0, raster_height = 0;
    char *size = strstr(encoded, ",s=");
    assert(size && sscanf(size, ",s=%d,v=%d", &raster_width, &raster_height) == 2);
    /* The uncompressed Chafa fallback may pad to whole cells; placement crops it back. */
    assert(raster_width >= 3 && raster_height >= 7 && raster_width <= 12 && raster_height <= 12);
    unsigned char packed[2048], rgb[12 * 12 * 4 + 1];
    int length = av_base64_decode(packed, payload, sizeof(packed));
    assert(length > 0);
    bool compressed = strstr(encoded, ",o=z,") != NULL;
    int channels = compressed ? 3 : 4;
    size_t expected = (size_t)raster_width * raster_height * channels;
    if (compressed) {
        assert(raster_width == 3 && raster_height == 7);
        GZlibDecompressor *codec = g_zlib_decompressor_new(G_ZLIB_COMPRESSOR_FORMAT_ZLIB);
        gsize consumed = 0, written = 0;
        assert(g_converter_convert(G_CONVERTER(codec), packed, (size_t)length, rgb, sizeof(rgb),
                                   G_CONVERTER_INPUT_AT_END, &consumed, &written,
                                   NULL) == G_CONVERTER_FINISHED);
        g_object_unref(codec);
        assert(consumed == (size_t)length && written == expected);
    } else {
        assert((size_t)length == expected);
        memcpy(rgb, packed, expected);
    }
    for (int y = 0; y < 7; ++y)
        for (int x = 0; x < 3; ++x) {
            size_t at = (size_t)(y * raster_width + x) * channels;
            assert(rgb[at] == (x + 4) * 20 && rgb[at + 1] == (y + 2) * 20 && rgb[at + 2] == 17);
            if (channels == 4)
                assert(rgb[at + 3] == 255);
        }
    graphics_image_free(&image);
    assert(!graphics_image_encode_region_id(pixels, 12, 12, 0, 0, 12, 0, t, 42, &image));
    assert(!image.data);
}
static void preview_crops(void)
{
    unsigned char pixels[12 * 36 * 3];
    memset(pixels, 127, sizeof(pixels));
    graphics_terminal t = {.protocol = GRAPHICS_SIXEL, .cell_width = 4, .cell_height = 6};
    for (int mode = 0; mode < 2; ++mode) {
        graphics_image image;
        assert(graphics_image_encode_preview(pixels, 12, 36, t, 123, &image));
        assert(image.crop_count == 20 && graphics_image_bytes(&image) > image.length);
        const graphics_image *crop = graphics_image_crop(&image, 6, 12);
        assert(crop && crop->height == 18 && crop->rows == 3 && crop->id == image.id);
        assert(crop->revision != image.revision && crop->data);
        assert(!graphics_image_crop(&image, 36, 0));
        graphics_image_free(&image);
        assert(!image.data && !image.crops);
        /* A partially filled last cell must disappear when clipping that row. */
        t.cell_height = 16;
        assert(graphics_image_encode_preview(pixels, 12, 36, t, 123, &image));
        crop = graphics_image_crop(&image, 0, 4);
        assert(crop && crop->height == 32 && crop->rows == 2);
        crop = graphics_image_crop(&image, 16, 4);
        assert(crop && crop->height == 16 && crop->rows == 1);
        graphics_image_free(&image);
        t.cell_height = 6;
        t.protocol = GRAPHICS_ITERM2;
    }
}
static void measured_media(void *context, const message_media *item, int available_width,
                           int *width, int *height)
{
    (void)context;
    assert(item->kind == AUTH_MEDIA_ATTACHMENT && available_width > 8);
    *width = 8;
    *height = 10;
}
static void modal_geometry(void)
{
    media_modal_layout g;
    int widths[] = {44, 79, 80, 100, 160}, heights[] = {14, 24, 30, 50};
    for (size_t c = 0; c < sizeof(widths) / sizeof(*widths); ++c)
        for (size_t r = 0; r < sizeof(heights) / sizeof(*heights); ++r)
            for (int info = 0; info < 2; ++info) {
                assert(media_modal_geometry(widths[c], heights[r], info != 0, 0, 0, 2, 1, &g));
                assert(g.x >= 4 && g.y >= 2 && g.x + g.width <= widths[c] - 4);
                if (widths[c] >= 80)
                    assert(g.x >= 30);
                assert(g.image_x >= g.area_x && g.image_x + 2 <= g.area_x + g.area_width);
                assert(g.image_y >= g.area_y && g.image_y + 1 <= g.area_y + g.area_height);
                int before = g.image_x - g.area_x,
                    after = g.area_x + g.area_width - (g.image_x + 2);
                assert(before == after || before + 1 == after);
                int above = g.image_y - g.area_y,
                    below = g.area_y + g.area_height - (g.image_y + 1);
                assert(above == below || above + 1 == below);
                assert(media_modal_contains(&g, g.y, g.x));
                assert(!media_modal_contains(&g, g.y - 1, g.x));
                assert(!media_modal_contains(&g, g.y, g.x + g.width));
                if (info)
                    assert(g.info_x > g.button_x + g.button_width - 1);
                assert(!g.nav_width && !g.prev_x && !g.next_x);
                /* Text blocks (7x3) and framed blocks (9x5) alike. */
                for (int picture = 0; picture < 2; ++picture) {
                    int columns = picture ? 9 : 7, rows = picture ? 5 : 3;
                    media_modal_layout nav;
                    assert(media_modal_geometry(widths[c], heights[r], info != 0, columns, rows, 2,
                                                1, &nav));
                    if (nav.nav_width) {
                        /* Side buttons centered on the modal's middle row, clear of the
                         * picture area and of the header and footer rows. */
                        assert(nav.nav_width == columns && nav.nav_height >= 1 &&
                               nav.nav_height <= rows);
                        assert(nav.nav_y + nav.nav_height / 2 == nav.y + nav.height / 2);
                        assert(nav.nav_y > nav.y + 1 &&
                               nav.nav_y + nav.nav_height < nav.y + nav.height - 1);
                        assert(nav.prev_x == nav.x + 1);
                        assert(nav.prev_x + nav.nav_width < nav.area_x);
                        assert(nav.area_x + nav.area_width < nav.next_x);
                        assert(nav.next_x + nav.nav_width < nav.x + nav.width);
                        if (info)
                            assert(nav.next_x + nav.nav_width < nav.info_x);
                        assert(nav.image_x >= nav.area_x &&
                               nav.image_x + 2 <= nav.area_x + nav.area_width);
                    } else
                        assert(nav.area_x == g.area_x && nav.area_width == g.area_width);
                }
                media_modal_layout toggled;
                assert(media_modal_geometry(widths[c], heights[r], !info, 0, 0, 2, 1, &toggled));
                assert(g.button_x == toggled.button_x && g.button_y == toggled.button_y &&
                       g.button_width == toggled.button_width);
            }
    assert(!media_modal_geometry(29, 24, false, 0, 0, 1, 1, &g));
    assert(!media_modal_geometry(80, 11, false, 0, 0, 1, 1, &g));
}
static void player_controls(void)
{
    int widths[] = {9, 11, 19, 20, 21, 27, 28, 40, 80, 120};
    for (size_t i = 0; i < sizeof(widths) / sizeof(*widths); ++i) {
        media_controls_layout g;
        assert(media_controls_geometry(2, 3, widths[i], &g));
        assert(g.play_x == 3 && g.play_width >= 1);
        assert(g.timeline_x - 1 > g.play_x + g.play_width);
        assert(g.timeline_width >= 1 && g.volume_width >= 1);
        assert(g.volume_x - 1 > g.timeline_x + g.timeline_width);
        assert(g.volume_x + g.volume_width < 3 + widths[i]);
        if (g.percent_x >= 0)
            assert(g.percent_x > g.volume_x + g.volume_width && g.percent_x + 4 <= 3 + widths[i]);
        double fraction;
        assert(media_controls_hit(&g, 1, g.play_x, &fraction) == MEDIA_CONTROL_NONE);
        assert(media_controls_hit(&g, 2, g.play_x - 1, &fraction) == MEDIA_CONTROL_NONE);
        assert(media_controls_hit(&g, 2, g.play_x, &fraction) == MEDIA_CONTROL_PLAY);
        assert(media_controls_hit(&g, 2, g.timeline_x - 1, &fraction) == MEDIA_CONTROL_SEEK &&
               fraction == 0);
        assert(media_controls_hit(&g, 2, g.timeline_x + g.timeline_width, &fraction) ==
                   MEDIA_CONTROL_SEEK &&
               fraction == 1);
        assert(media_controls_hit(&g, 2, g.volume_x - 1, &fraction) == MEDIA_CONTROL_VOLUME &&
               fraction == 0);
        assert(media_controls_hit(&g, 2, g.volume_x + g.volume_width, &fraction) ==
                   MEDIA_CONTROL_VOLUME &&
               fraction == 1);
    }
    media_controls_layout g;
    assert(!media_controls_geometry(2, 3, 8, &g));
    assert(!media_controls_geometry(-1, 3, 40, &g));
}
static void audio_options(void)
{
    int widths[] = {13, 20, 28, 29, 35, 38, 80};
    for (size_t i = 0; i < sizeof(widths) / sizeof(*widths); ++i) {
        media_audio_layout g;
        assert(media_audio_geometry(4, 3, widths[i], &g));
        int end = 3 + widths[i];
        assert(g.slower_x == 3 && g.speed_x == g.slower_x + 4);
        assert(g.faster_x == g.speed_x + MEDIA_AUDIO_SPEED_WIDTH + 1 && g.faster_x + 3 <= end);
        assert(!g.loop_width || (g.loop_x > g.faster_x + 3 && g.loop_x + g.loop_width <= end));
        assert(!g.stop_width || (g.loop_width && g.stop_x > g.loop_x + g.loop_width &&
                                 g.stop_x + g.stop_width <= end));
        assert((g.loop_width != 0) == (widths[i] >= 29));
        assert((g.stop_width != 0) == (widths[i] >= 38));
        assert(media_audio_hit(&g, 3, g.slower_x) == MEDIA_AUDIO_NONE);
        assert(media_audio_hit(&g, 4, g.slower_x) == MEDIA_AUDIO_SLOWER);
        assert(media_audio_hit(&g, 4, g.slower_x + 2) == MEDIA_AUDIO_SLOWER);
        assert(media_audio_hit(&g, 4, g.speed_x) == MEDIA_AUDIO_NONE);
        assert(media_audio_hit(&g, 4, g.faster_x + 2) == MEDIA_AUDIO_FASTER);
        if (g.loop_width)
            assert(media_audio_hit(&g, 4, g.loop_x + g.loop_width - 1) == MEDIA_AUDIO_LOOP);
        if (g.stop_width)
            assert(media_audio_hit(&g, 4, g.stop_x) == MEDIA_AUDIO_STOP);
    }
    media_audio_layout g;
    assert(!media_audio_geometry(4, 3, 12, &g));
    assert(!media_audio_geometry(-1, 3, 40, &g));
}

static void attachment_layout(void)
{
    json_error_t error;
    json_t *m = json_loads("{\"id\":\"00000000-0000-4000-8000-000000000001\",\"attachments\":[{"
                           "\"id\":\"00000000-0000-4000-8000-000000000002\",\"thumbnail_id\":"
                           "\"00000000-0000-4000-8000-000000000003\",\"mime_type\":\"image/"
                           "gif\",\"original_file_name\":\"example.gif\",\"size_bytes\":43562,"
                           "\"moderation_status\":\"clean\"}]}",
                           0, &error);
    assert(m);
    message_blocks b;
    assert(message_blocks_build_sized(&b, m, "Sender", "", 80, true, measured_media, NULL));
    assert(b.media_count == 1 && b.media[0].kind == AUTH_MEDIA_ATTACHMENT);
    assert(b.media[0].size_known && b.media[0].size_bytes == 43562);
    assert(!strcmp(b.media[0].original_file_name, "example.gif"));
    assert(!strcmp(b.media[0].moderation, "clean"));
    assert(!strcmp(b.media[0].thumbnail_id, "00000000-0000-4000-8000-000000000003"));
    int media_rows = 0;
    for (size_t r = 0; r < b.count; ++r) {
        for (int c = 0; c < b.rows[r].count; ++c) {
            const char *text = b.rows[r].segments[c].text;
            assert(!strstr(text, "Anexo:") && !strstr(text, "Tipo:") &&
                   !strstr(text, "Moderação:") && !strstr(text, "[Imagem]"));
        }
        for (int k = 0; k < b.rows[r].media_count; ++k) {
            assert(b.rows[r].media[k].width == 8 && b.rows[r].media[k].height == 10);
            ++media_rows;
        }
    }
    assert(media_rows == 10);
    message_blocks_free(&b);
    assert(message_blocks_build(&b, m, "Sender", "", 80, false));
    /* Without graphics the attachment is a file card: name, size and a
     * download button, whose region points back at the attachment. */
    bool name = false, size = false, button = false;
    for (size_t r = 0; r < b.count; ++r)
        for (int c = 0; c < b.rows[r].count; ++c) {
            const char *text = b.rows[r].segments[c].text;
            name |= !strcmp(text, "example.gif");
            size |= !strcmp(text, "42.54 KB");
            button |= !strcmp(text, "[ ↓ ]");
            assert(!strstr(text, "Anexo:") && !strstr(text, "Tipo:"));
        }
    assert(name && size && button);
    assert(b.file_count == 1 && b.files[0].index == 0 && b.files[0].width == 5);
    assert(b.rows[b.files[0].row].card && b.rows[b.files[0].row].segments[2].x == b.files[0].x);
    message_blocks_free(&b);
    json_decref(m);
}
static void file_card_layout(void)
{
    /* Two plain files, one with markup-like and control characters in its
     * name: the card never emits the control sequence and keeps one button
     * per attachment, in order. */
    json_t *m = json_pack("{s:s,s:[{s:s,s:s,s:s,s:i},{s:s,s:s,s:s,s:i,s:s}]}", "id",
                          "00000000-0000-4000-8000-000000000001", "attachments", "id",
                          "00000000-0000-4000-8000-000000000002", "mime_type", "application/zip",
                          "original_file_name", "mouse-scroll-fix-1.0.0.jar", "size_bytes", 2517,
                          "id", "00000000-0000-4000-8000-000000000003", "mime_type", "text/plain",
                          "original_file_name", "evil\x1b[2Jname.txt", "size_bytes",
                          5 * 1024 * 1024, "moderation_status", "blocked");
    assert(m);
    app_mode_set(APP_MODE_NORMAL);
    for (int graphics = 0; graphics < 2; ++graphics) {
        message_blocks b;
        assert(message_blocks_build(&b, m, "Sender", "", 80, graphics != 0));
        assert(b.media_count == 0 && b.file_count == 2);
        assert(b.files[0].index == 0 && b.files[1].index == 1 && b.files[0].row < b.files[1].row);
        bool kb = false, mb = false;
        for (size_t r = 0; r < b.count; ++r)
            for (int c = 0; c < b.rows[r].count; ++c) {
                const char *text = b.rows[r].segments[c].text;
                assert(!strchr(text, 0x1b));
                kb |= !strcmp(text, "2.46 KB");
                mb |= strstr(text, "5.00 MB") && strstr(text, "Moderação: blocked");
            }
        assert(kb && mb);
        message_blocks_free(&b);
    }
    /* Ultralight keeps plain text: no card, no button. */
    app_mode_set(APP_MODE_ULTRALIGHT);
    message_blocks b;
    assert(message_blocks_build(&b, m, "Sender", "", 80, false));
    assert(b.file_count == 0);
    message_blocks_free(&b);
    app_mode_set(APP_MODE_NORMAL);
    char label[48];
    message_file_size_label(0, label, sizeof(label));
    assert(!strcmp(label, "0 bytes"));
    message_file_size_label(1024 * 1024 * 3 / 2, label, sizeof(label));
    assert(!strcmp(label, "1.50 MB"));
    message_file_size_label(-1, label, sizeof(label));
    assert(strstr(label, "desconhecido"));
    json_decref(m);
}
static bool blocks_text(const message_blocks *b, const char *needle)
{
    for (size_t r = 0; r < b->count; ++r)
        for (int c = 0; c < b->rows[r].count; ++c)
            if (strstr(b->rows[r].segments[c].text, needle))
                return true;
    return false;
}
static void spoiler_cards(void)
{
    /* A hidden spoiler is a card with its kind and size: no name, no preview
     * and no media item, so nothing of it is requested. A shown one is an
     * ordinary attachment again. */
    json_t *m = json_pack(
        "{s:s,s:[{s:s,s:s,s:s,s:i,s:b,s:s},{s:s,s:s,s:s,s:i,s:b,s:b},{s:s,s:s,s:s,s:i,s:b}]}", "id",
        "00000000-0000-4000-8000-000000000001", "attachments", "id",
        "00000000-0000-4000-8000-000000000002", "mime_type", "image/png", "original_file_name",
        "the-ending.png", "size_bytes", 1024, "spoiler", 1, "moderation_status", "sensitive", "id",
        "00000000-0000-4000-8000-000000000003", "mime_type", "video/mp4", "original_file_name",
        "shown.mp4", "size_bytes", 2048, "spoiler", 1, "_papo_revealed", 1, "id",
        "00000000-0000-4000-8000-000000000004", "mime_type", "text/plain", "original_file_name",
        "notes.txt", "size_bytes", 10, "spoiler", 0);
    assert(m);
    app_mode_set(APP_MODE_NORMAL);
    for (int graphics = 0; graphics < 2; ++graphics) {
        message_blocks b;
        assert(message_blocks_build(&b, m, "Sender", "", 80, graphics != 0));
        assert(!blocks_text(&b, "the-ending") && blocks_text(&b, "notes.txt"));
        assert(blocks_text(&b, "Spoiler") && blocks_text(&b, "[ Mostrar ]"));
        assert(blocks_text(&b, "Imagem · 1.00 KB · Moderação: sensitive"));
        assert(b.spoiler_count == 1 && b.spoilers[0].index == 0);
        const message_spoiler_region *s = &b.spoilers[0];
        assert(s->rows == 4 && b.rows[s->row].card && s->button_width == 11);
        assert(s->button_row == s->row + 1 && s->button_x + s->button_width < s->width);
        assert(b.rows[s->button_row].segments[2].x == s->button_x);
        for (size_t i = 0; i < b.media_count; ++i)
            assert(strcmp(b.media[i].id, "00000000-0000-4000-8000-000000000002"));
        assert(b.media_count == 1 && !strcmp(b.media[0].original_file_name, "shown.mp4"));
        message_blocks_free(&b);
    }
    /* Too narrow for the button: the card still shows the spoiler on a click. */
    message_blocks b;
    assert(message_blocks_build(&b, m, "Sender", "", 20, false));
    assert(b.spoiler_count == 1 && !b.spoilers[0].button_width && !blocks_text(&b, "the-ending"));
    message_blocks_free(&b);
    /* Ultralight writes a line without the name, which a click also shows. */
    app_mode_set(APP_MODE_ULTRALIGHT);
    assert(message_blocks_build(&b, m, "Sender", "", 80, false));
    assert(blocks_text(&b, "Imagem: Spoiler · 1024 bytes") && !blocks_text(&b, "the-ending"));
    assert(blocks_text(&b, "Vídeo: shown.mp4") && b.spoiler_count == 1 &&
           !b.spoilers[0].button_width && b.spoilers[0].rows == 1);
    message_blocks_free(&b);
    app_mode_set(APP_MODE_NORMAL);
    json_decref(m);
    /* A file named SPOILER_ is a spoiler even when the server did not mark
     * it, such as one sent before servers marked them. */
    m = json_pack("{s:s,s:[{s:s,s:s,s:s,s:i,s:b}]}", "id", "00000000-0000-4000-8000-000000000001",
                  "attachments", "id", "00000000-0000-4000-8000-000000000005", "mime_type",
                  "image/png", "original_file_name", "SPOILER_capa.png", "size_bytes", 10,
                  "spoiler", 0);
    assert(message_blocks_build(&b, m, "Sender", "", 80, true));
    assert(b.spoiler_count == 1 && b.media_count == 0 && !blocks_text(&b, "capa"));
    message_blocks_free(&b);
    json_decref(m);
}
static void gallery_measure(void *context, const message_media *item, int available_width,
                            int *width, int *height)
{
    const int (*sizes)[2] = context;
    assert(item->position < 4);
    int w = sizes[item->position][0], h = sizes[item->position][1];
    *width = w < available_width ? w : available_width;
    *height = h * *width / w;
    if (*height < 1)
        *height = 1;
}
static void gallery_regions(const message_blocks *b, int positions[4][4])
{
    int found = 0;
    for (size_t r = 0; r < b->count; ++r) {
        const message_row *row = &b->rows[r];
        assert(row->y >= 0 && row->y < b->height);
        for (int k = 0; k < row->media_count; ++k) {
            const message_media_region *region = &row->media[k];
            if (region->row)
                continue;
            assert(region->index >= 0 && region->index < 4);
            int *p = positions[region->index];
            p[0] = row->indent + row->x + region->x;
            p[1] = row->y;
            p[2] = region->width;
            p[3] = region->height;
            ++found;
        }
    }
    assert(found == 4);
    assert(b->rows[b->count - 1].y == b->height - 1);
}
static void image_gallery(void)
{
    json_t *m =
        json_pack("{s:s,s:[]}", "id", "00000000-0000-4000-8000-000000000001", "attachments");
    assert(m);
    for (int i = 0; i < 4; ++i) {
        char id[37];
        snprintf(id, sizeof(id), "00000000-0000-4000-8000-%012d", i + 10);
        assert(!json_array_append_new(json_object_get(m, "attachments"),
                                      json_pack("{s:s,s:s}", "id", id, "mime_type", "image/png")));
    }
    const int sizes[4][2] = {{8, 4}, {12, 2}, {10, 6}, {20, 3}};
    const int widths[] = {34, 33, 12}, heights[] = {12, 13, 18};
    const int expected[3][4][2] = {{{0, 1}, {10, 1}, {24, 1}, {0, 8}},
                                   {{0, 1}, {10, 1}, {0, 6}, {12, 6}},
                                   {{0, 1}, {0, 6}, {0, 9}, {0, 16}}};
    for (size_t w = 0; w < sizeof(widths) / sizeof(*widths); ++w) {
        message_blocks b;
        int positions[4][4] = {{0}};
        assert(message_blocks_build_sized(&b, m, "Sender", "", widths[w] + 6, true, gallery_measure,
                                          (void *)sizes));
        int headers = 0;
        for (size_t i = 0; i < b.count; ++i)
            headers += b.rows[i].header;
        assert(b.height == heights[w] - 1 + headers);
        gallery_regions(&b, positions);
        for (int i = 0; i < 4; ++i) {
            assert(positions[i][0] == expected[w][i][0] + 6 &&
                   positions[i][1] == expected[w][i][1] - 1 + headers);
            assert(positions[i][0] + positions[i][2] <= widths[w] + 6);
        }
        message_blocks_free(&b);
    }
    message_blocks b;
    assert(message_blocks_build(&b, m, "Sender", "", 34, false));
    assert(b.height == (int)b.count);
    for (size_t r = 0; r < b.count; ++r)
        assert(b.rows[r].x == 0 && b.rows[r].y == (int)r);
    message_blocks_free(&b);
    json_decref(m);
}
static void embed_gallery(void)
{
    json_t *m = json_pack("{s:s,s:[]}", "id", "00000000-0000-4000-8000-000000000001", "embeds");
    assert(m);
    for (int i = 0; i < 4; ++i) {
        char id[37];
        snprintf(id, sizeof(id), "00000000-0000-4000-8000-%012d", i + 10);
        assert(!json_array_append_new(json_object_get(m, "embeds"),
                                      json_pack("{s:s,s:s,s:s,s:{s:s}}", "id", id, "source_type",
                                                "link", "title", "Prévia 界", "thumbnail",
                                                "mime_type", "image/png")));
    }
    const int sizes[4][2] = {{8, 4}, {8, 4}, {8, 4}, {8, 4}};
    message_blocks b;
    int positions[4][4] = {{0}};
    assert(
        message_blocks_build_sized(&b, m, "Sender", "", 49, true, gallery_measure, (void *)sizes));
    gallery_regions(&b, positions);
    assert(positions[0][1] == positions[1][1] && positions[1][1] == positions[2][1]);
    assert(positions[1][0] - positions[0][0] == 15 && positions[2][0] - positions[1][0] == 15);
    assert(positions[3][0] == positions[0][0] && positions[3][1] == positions[0][1] + 9);
    int titles = 0;
    for (size_t r = 0; r < b.count; ++r)
        for (int s = 0; s < b.rows[r].count; ++s) {
            const message_segment *segment = &b.rows[r].segments[s];
            if (!strcmp(segment->text, "Prévia 界")) {
                assert(segment->bold && b.rows[r].x + segment->x < 43);
                ++titles;
            }
        }
    assert(titles == 4 && b.height < (int)b.count);
    message_blocks_free(&b);
    json_decref(m);
}
static void embed_author_unique(void)
{
    const char *fixtures[] = {
        "{\"embeds\":[{\"author\":{\"name\":\"Author\"},\"site_name\":\"Author\"}]}",
        "{\"embeds\":[{\"author\":{\"name\":\"Author\"},\"provider\":\"Author\"}]}",
        "{\"embeds\":[{\"author\":{\"name\":\"Author\"},\"site_name\":\"Publisher\"}]}"};
    for (size_t f = 0; f < sizeof(fixtures) / sizeof(*fixtures); ++f) {
        json_error_t error;
        json_t *m = json_loads(fixtures[f], 0, &error);
        assert(m);
        for (int graphics = 0; graphics < 2; ++graphics) {
            message_blocks blocks;
            assert(message_blocks_build(&blocks, m, "Sender", "", 80, graphics != 0));
            int authors = 0, publishers = 0;
            for (size_t r = 0; r < blocks.count; ++r)
                for (int c = 0; c < blocks.rows[r].count; ++c) {
                    authors += !strcmp(blocks.rows[r].segments[c].text, "Author");
                    publishers += !strcmp(blocks.rows[r].segments[c].text, "Publisher");
                }
            assert(authors == 1 && publishers == (f == 2));
            message_blocks_free(&blocks);
        }
        json_decref(m);
    }
}
static void attachment_mime_types(void)
{
    const struct {
        const char *json;
        bool media, video;
    } fixtures[] = {{"{}", false, false},
                    {"{\"mime_type\":null}", false, false},
                    {"{\"mime_type\":42}", false, false},
                    {"{\"mime_type\":\"\"}", false, false},
                    {"{\"mime_type\":\"image\"}", false, false},
                    {"{\"mime_type\":\"video\"}", false, false},
                    {"{\"mime_type\":\"application/pdf\"}", false, false},
                    {"{\"mime_type\":\"image/png\"}", true, false},
                    {"{\"mime_type\":\"image/gif\"}", true, false},
                    {"{\"mime_type\":\"video/mp4\"}", true, true}};
    for (size_t f = 0; f < sizeof(fixtures) / sizeof(fixtures[0]); ++f) {
        json_t *attachment = json_loads(fixtures[f].json, 0, NULL);
        assert(attachment);
        assert(!json_object_set_new(attachment, "id",
                                    json_string("00000000-0000-4000-8000-000000000002")));
        json_t *m = json_pack("{s:s,s:[o]}", "id", "00000000-0000-4000-8000-000000000001",
                              "attachments", attachment);
        assert(m);
        for (int mode = APP_MODE_NORMAL; mode <= APP_MODE_ULTRALIGHT; ++mode) {
            app_mode_set((app_mode)mode);
            for (int graphics = 0; graphics < 2; ++graphics) {
                message_blocks blocks;
                assert(message_blocks_build(&blocks, m, "Sender", "", 80, graphics != 0));
                assert(blocks.media_count ==
                       (size_t)(fixtures[f].media && mode != APP_MODE_ULTRALIGHT));
                if (blocks.media_count)
                    assert(blocks.media[0].video == fixtures[f].video);
                message_blocks_free(&blocks);
            }
        }
        json_decref(m);
    }
    app_mode_set(APP_MODE_NORMAL);
}
static void attachment_video_extensions(void)
{
    const struct {
        const char *mime, *name, *label;
        bool media, video, audio;
    } fixtures[] = {{"application/octet-stream", "movie.mp4", "Vídeo: ", true, true, false},
                    {"application/octet-stream", "movie.MOV", "Vídeo: ", true, true, false},
                    {"application/octet-stream", "clip.webm", "Vídeo: ", true, true, false},
                    {"application/octet-stream", "notes.txt", "Anexo: ", false, false, false},
                    {"application/octet-stream", "movie", "Anexo: ", false, false, false},
                    {"application/octet-stream", "movie.", "Anexo: ", false, false, false},
                    {"application/octet-stream", "photo.png", "Anexo: ", false, false, false},
                    {"application/ogg", "clip.ogv", "Vídeo: ", true, true, false},
                    {"video/avi", "clip.avi", "Vídeo: ", true, true, false},
                    {"image/png", "clip.mp4", "Imagem: ", true, false, false},
                    {"audio/mpeg", "song.mp3", "Áudio: ", true, true, true},
                    {"audio/wave", "unnamed", "Áudio: ", true, true, true},
                    {"application/octet-stream", "voz.M4A", "Áudio: ", true, true, true},
                    {"application/octet-stream", "faixa.flac", "Áudio: ", true, true, true},
                    {"application/octet-stream", "nota.opus", "Áudio: ", true, true, true},
                    {"application/ogg", "voz.ogg", "Áudio: ", true, true, true},
                    {"application/ogg", "voz", "Anexo: ", false, false, false},
                    {"text/plain", "song.mp3", "Anexo: ", false, false, false},
                    {"video/mp4", "song.m4a", "Vídeo: ", true, true, false},
                    {"image/png", "cover.mp3", "Imagem: ", true, false, false}};
    for (size_t f = 0; f < sizeof(fixtures) / sizeof(fixtures[0]); ++f) {
        json_t *attachment =
            json_pack("{s:s,s:s,s:s}", "id", "00000000-0000-4000-8000-000000000002", "mime_type",
                      fixtures[f].mime, "original_file_name", fixtures[f].name);
        assert(attachment);
        json_t *m = json_pack("{s:s,s:[o]}", "id", "00000000-0000-4000-8000-000000000001",
                              "attachments", attachment);
        assert(m);
        for (int mode = APP_MODE_NORMAL; mode <= APP_MODE_ULTRALIGHT; ++mode) {
            app_mode_set((app_mode)mode);
            for (int graphics = 0; graphics < 2; ++graphics) {
                message_blocks blocks;
                assert(message_blocks_build(&blocks, m, "Sender", "", 80, graphics != 0));
                assert(blocks.media_count ==
                       (size_t)(fixtures[f].media && mode != APP_MODE_ULTRALIGHT));
                if (blocks.media_count) {
                    assert(blocks.media[0].video == fixtures[f].video);
                    assert(blocks.media[0].audio == fixtures[f].audio);
                }
                if (fixtures[f].audio && mode != APP_MODE_ULTRALIGHT) {
                    /* One clickable label row, no preview rows to download. */
                    const char *prefix = "[▶] ";
                    bool labeled = false;
                    int regions = 0;
                    for (size_t r = 0; r < blocks.count; ++r) {
                        for (int k = 0; k < blocks.rows[r].media_count; ++k)
                            regions += blocks.rows[r].media[k].height == 0;
                        for (int k = 0; k < blocks.rows[r].count; ++k)
                            labeled |=
                                blocks.rows[r].segments[k].text &&
                                !strncmp(blocks.rows[r].segments[k].text, prefix, strlen(prefix));
                    }
                    assert(labeled && regions >= 1);
                    assert(blocks.media[0].kind == AUTH_MEDIA_ATTACHMENT);
                }
                if (mode == APP_MODE_ULTRALIGHT) {
                    bool labeled = false;
                    for (size_t r = 0; r < blocks.count; ++r)
                        for (int k = 0; k < blocks.rows[r].count; ++k)
                            labeled |= blocks.rows[r].segments[k].text &&
                                       !strncmp(blocks.rows[r].segments[k].text, fixtures[f].label,
                                                strlen(fixtures[f].label));
                    assert(labeled);
                }
                message_blocks_free(&blocks);
            }
        }
        json_decref(m);
    }
    app_mode_set(APP_MODE_NORMAL);
}
/* The server sniffs SVG as XML, plain text or HTML; the name decides. */
static void attachment_svg_types(void)
{
    const struct {
        const char *mime, *name;
        bool svg;
    } fixtures[] = {{"image/svg+xml", "logo.svg", true},
                    {"text/xml; charset=utf-8", "logo.svg", true},
                    {"text/plain; charset=utf-8", "LOGO.SVG", true},
                    {"text/html; charset=utf-8", "drawing.svg", true},
                    {"application/x-gzip", "logo.svgz", true},
                    {"application/octet-stream", "logo.svg", true},
                    {"text/plain; charset=utf-8", "notes.txt", false},
                    {"text/html; charset=utf-8", "page.html", false},
                    {"text/plain; charset=utf-8", "svg", false},
                    {"image/png", "logo.svg", false},
                    {"video/mp4", "logo.svg", false}};
    for (size_t f = 0; f < sizeof(fixtures) / sizeof(fixtures[0]); ++f) {
        json_t *attachment =
            json_pack("{s:s,s:s,s:s}", "id", "00000000-0000-4000-8000-000000000002", "mime_type",
                      fixtures[f].mime, "original_file_name", fixtures[f].name);
        json_t *m = json_pack("{s:s,s:[o]}", "id", "00000000-0000-4000-8000-000000000001",
                              "attachments", attachment);
        assert(m);
        message_blocks blocks;
        assert(message_blocks_build(&blocks, m, "Sender", "", 80, true));
        bool svg = blocks.media_count && blocks.media[0].svg;
        assert(svg == fixtures[f].svg);
        if (svg)
            assert(!blocks.media[0].video && !blocks.media[0].audio &&
                   blocks.media[0].kind == AUTH_MEDIA_ATTACHMENT);
        message_blocks_free(&blocks);
        app_mode_set(APP_MODE_ULTRALIGHT);
        assert(message_blocks_build(&blocks, m, "Sender", "", 80, true));
        assert(!blocks.media_count);
        bool labeled = false;
        for (size_t r = 0; r < blocks.count; ++r)
            for (int k = 0; k < blocks.rows[r].count; ++k)
                labeled |= blocks.rows[r].segments[k].text &&
                           !strncmp(blocks.rows[r].segments[k].text, "Imagem: ", 8);
        assert(labeled == (fixtures[f].svg || !strncmp(fixtures[f].mime, "image/", 6)));
        message_blocks_free(&blocks);
        app_mode_set(APP_MODE_NORMAL);
        json_decref(m);
    }
}
static size_t content_rows(const message_blocks *b)
{
    size_t rows = 0;
    for (size_t r = 0; r < b->count; ++r)
        for (int k = 0; k < b->rows[r].count; ++k)
            if (!strcmp(b->rows[r].segments[k].key, "content"))
                ++rows;
    return rows;
}
static void exact_width_content(void)
{
    /* Messages have no end-of-line cursor: text filling the drawable column
     * must not wrap a trailing space into an empty extra line, and trailing
     * spaces that overflow the column are dropped instead of wrapping. */
    enum { WIDTH = 80, GUTTER = 6 };
    char filled[WIDTH - GUTTER + 1], spaced[WIDTH - GUTTER + 1], trailing[WIDTH - GUTTER + 3];
    memset(filled, 'x', WIDTH - GUTTER);
    filled[WIDTH - GUTTER] = 0;
    memset(spaced, 'x', WIDTH - GUTTER - 1);
    spaced[WIDTH - GUTTER - 1] = ' ';
    spaced[WIDTH - GUTTER] = 0;
    memset(trailing, 'x', WIDTH - GUTTER);
    trailing[WIDTH - GUTTER] = ' ';
    trailing[WIDTH - GUTTER + 1] = ' ';
    trailing[WIDTH - GUTTER + 2] = 0;
    const char *variants[] = {filled, spaced, trailing};
    app_mode_set(APP_MODE_NORMAL);
    for (size_t variant = 0; variant < sizeof(variants) / sizeof(*variants); ++variant) {
        json_t *m = json_pack("{s:s,s:s}", "id", "00000000-0000-4000-8000-000000000001", "content",
                              variants[variant]);
        assert(m);
        message_blocks b;
        assert(message_blocks_build(&b, m, "Author", "", WIDTH, false));
        assert(content_rows(&b) == 1);
        assert(b.count == 3); /* Header, content and the separator row. */
        message_blocks_free(&b);
        json_decref(m);
    }
}
static void video_preview_layout(void)
{
    json_t *m = json_loads("{\"id\":\"00000000-0000-4000-8000-000000000001\","
                           "\"attachments\":[{\"id\":\"00000000-0000-4000-8000-000000000002\","
                           "\"mime_type\":\"video/mp4\",\"original_file_name\":\"video.mp4\"}],"
                           "\"embeds\":[{\"id\":\"00000000-0000-4000-8000-000000000003\",\"video\":"
                           "{\"mime_type\":\"video/mp4\"}}]}",
                           0, NULL);
    assert(m);
    message_blocks b;
    assert(message_blocks_build(&b, m, "Author", "", 80, true));
    assert(b.media_count == 2 && b.media[0].video && b.media[1].video);
    /* Only the still cover carries the play mark, not the text link to the player. */
    assert(b.media[0].player_cover && !b.media[1].player_cover);
    bool poster = false, player_link = false;
    for (size_t r = 0; r < b.count; ++r)
        for (int i = 0; i < b.rows[r].media_count; ++i) {
            message_media_region *region = &b.rows[r].media[i];
            if (!region->index)
                poster |= region->height > 0;
            else {
                assert(region->height == 0);
                player_link = true;
            }
        }
    assert(poster && player_link);
    message_blocks_free(&b);
    json_decref(m);
    /* The cover of an embed opens its video, so it is marked too; the author's
     * avatar is not, and neither is a cover whose video the player cannot open
     * or the loop of a GIF site, which already plays in place. */
    static const struct {
        const char *url, *mime;
        bool cover, clip;
    } embeds[] = {{"https://example.test/watch", "video/mp4", true, false},
                  {"https://example.test/watch", "text/html", false, false},
                  {"https://tenor.com/view/loop", "video/mp4", false, true}};
    for (size_t e = 0; e < sizeof(embeds) / sizeof(embeds[0]); ++e) {
        m = json_pack("{s:s,s:[{s:s,s:s,s:{s:s,s:{}},s:{},s:{s:s}}]}", "id",
                      "00000000-0000-4000-8000-000000000001", "embeds", "id",
                      "00000000-0000-4000-8000-000000000003", "url", embeds[e].url, "author",
                      "name", "Site", "media", "thumbnail", "video", "mime_type", embeds[e].mime);
        assert(m && message_blocks_build(&b, m, "Author", "", 80, true));
        bool cover = false, clip = false;
        for (size_t i = 0; i < b.media_count; ++i) {
            assert(!b.media[i].player_cover || !strcmp(b.media[i].role, "thumbnail"));
            cover |= b.media[i].player_cover;
            clip |= b.media[i].clip;
        }
        assert(cover == embeds[e].cover && clip == embeds[e].clip);
        message_blocks_free(&b);
        json_decref(m);
    }
}
static void reactions_and_replies(void)
{
    json_t *m =
        json_pack("{s:s,s:s,s:s,s:[{s:s,s:i},{s:s,s:i},{s:s,s:i},{s:s,s:i}],s:[{s:s}]}", "id",
                  "00000000-0000-4000-8000-000000000001", "content", "Body", "reply_to",
                  "00000000-0000-4000-8000-000000000002", "reactions", "unicode", "👍", "count", 2,
                  "unicode", "😀", "count", 3, "unicode", "🔥", "count", 4, "unicode", "❤", "count",
                  0, "user_reactions", "unicode", "👍");
    assert(m);
    for (int width = 18; width <= 80; width += 62) {
        message_blocks b;
        assert(message_blocks_build(&b, m, "Author", "Original: quoted text", width, false));
        assert(b.reaction_count == 3 && b.reactions[0].mine && !b.reactions[1].mine);
        int content_indent = -1;
        bool muted = false;
        for (size_t r = 0; r < b.count; ++r)
            for (int k = 0; k < b.rows[r].count; ++k) {
                if (!strcmp(b.rows[r].segments[k].key, "content"))
                    content_indent = b.rows[r].indent;
                if (!strcmp(b.rows[r].segments[k].key, "reply"))
                    muted |= b.rows[r].segments[k].muted;
            }
        assert(muted && content_indent >= 0);
        for (size_t i = 0; i < b.reaction_count; ++i) {
            const message_reaction_region *r = &b.reactions[i];
            assert(b.rows[r->row].indent == content_indent);
            assert(b.rows[r->row].count == 1);
            assert(b.rows[r->row].x + r->width <= width - content_indent);
        }
        if (width == 80)
            assert(b.rows[b.reactions[0].row].y == b.rows[b.reactions[2].row].y);
        else
            assert(b.rows[b.reactions[0].row].y < b.rows[b.reactions[2].row].y);
        message_blocks_free(&b);
    }
    json_decref(m);
}
int main(void)
{
    assert(test_utf8_locale());
    init_graphemebreak();
    attachment_mime_types();
    attachment_video_extensions();
    exact_width_content();
    video_preview_layout();
    reactions_and_replies();
    cards();
    embed_layout();
    protocol();
    graphics_protocols();
    rectangular_crop();
    preview_crops();
    embed_author_unique();
    attachment_layout();
    file_card_layout();
    spoiler_cards();
    image_gallery();
    embed_gallery();
    modal_geometry();
    player_controls();
    audio_options();
    attachment_svg_types();
    puts("cards, terminal negotiation and Sixel/Kitty/iTerm2 pixels verified");
    return 0;
}
