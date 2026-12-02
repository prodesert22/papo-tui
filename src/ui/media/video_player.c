#include "ui/media/media_backend.h"
#include <fcntl.h>
#include <glib/gstdio.h>
#include <gmodule.h>
#include <libavutil/mem.h>
#include <libswscale/swscale.h>
#include <limits.h>
#include <mpv/client.h>
#include <mpv/render.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef G_OS_UNIX
#include <unistd.h>
#endif

/* Phones record a video held upright as sideways pixels plus a display rotation.
 * libmpv's software renderer draws the pixels as decoded and ignores that
 * rotation, or aborts on it in some releases, so mpv is told never to rotate
 * and the rotation of the file is applied here: the size is given upright, and
 * frames are rendered as stored and turned into place. */
typedef struct {
    mpv_handle *handle;
    mpv_render_context *render;
    video_info info;
    int turn;                          /* Clockwise degrees to show upright: 0, 90, 180 or 270. */
    int display_width, display_height; /* The size mpv reports, as stored. */
    double volume_target;
    unsigned char *rgba;
    size_t rgba_capacity;
    struct SwsContext *scale;
} video_player;
enum {
    PROP_PAUSE = 1,
    PROP_MUTE,
    PROP_POSITION,
    PROP_DURATION,
    PROP_VOLUME,
    PROP_WIDTH,
    PROP_HEIGHT,
    PROP_AUDIO,
    PROP_SPEED,
    PROP_LOOP,
    PROP_ENDED,
    PROP_DECODER,
    PROP_ROTATION
};
/* Optional developer diagnostics: PAPO_VIDEO_DIAGNOSTICS names a private file
 * that receives how each video was asked to be decoded and what decodes it.
 * What is played, its name or its address, never reaches it. */
static void diagnostic(const char *what, const char *value)
{
    static FILE *file;
    static gsize once;
    if (g_once_init_enter(&once)) {
        const char *path = g_getenv("PAPO_VIDEO_DIAGNOSTICS");
        if (path && *path) {
#ifdef G_OS_UNIX
            int fd = open(path, O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW | O_CLOEXEC, 0600);
            file = fd >= 0 ? fdopen(fd, "a") : NULL;
            if (!file && fd >= 0)
                close(fd);
#else
            file = g_fopen(path, "a");
#endif
        }
        g_once_init_leave(&once, 1);
    }
    if (!file)
        return;
    fprintf(file, "%.3f %s %s\n", g_get_monotonic_time() / 1e6, what, value);
    fflush(file);
}
static void close_player(void *context)
{
    video_player *p = context;
    if (!p)
        return;
    if (p->render)
        mpv_render_context_free(p->render);
    if (p->handle)
        mpv_terminate_destroy(p->handle);
    sws_freeContext(p->scale);
    av_free(p->rgba);
    free(p);
}
/* Only the loopback media bridge may use HTTP; every other input keeps the
 * file-only policy. The bridge binds 127.0.0.1 and serves one random token. */
static bool loopback_url(const char *path)
{
    static const char prefix[] = "http://127.0.0.1:";
    if (!path || strncmp(path, prefix, sizeof(prefix) - 1))
        return false;
    const char *p = path + sizeof(prefix) - 1;
    unsigned port = 0, digits = 0;
    while (g_ascii_isdigit(*p)) {
        port = port * 10U + (unsigned)(*p - '0');
        ++p;
        if (++digits > 5)
            return false;
    }
    if (!digits || port < 1 || port > 65535 || *p != '/')
        return false;
    ++p;
    if (strlen(p) != 32)
        return false;
    for (unsigned i = 0; i < 32; ++i)
        if (!g_ascii_isxdigit(p[i]))
            return false;
    return true;
}
static void *open_player(const char *path, bool hardware)
{
    video_player *p = calloc(1, sizeof(*p));
    if (!p)
        return NULL;
    p->handle = mpv_create();
    if (!p->handle)
        goto error;
    const char *options[][2] = {{"config", "no"},
                                {"terminal", "no"},
                                {"load-scripts", "no"},
                                {"ytdl", "no"},
                                {"input-terminal", "no"},
                                {"input-default-bindings", "no"},
                                {"vo", "libmpv"},
                                /* The card decodes when it takes the format and
                                 * hands the frames back; the processor otherwise. */
                                {"hwdec", hardware ? "auto-copy" : "no"},
                                {"keep-open", "yes"},
                                {"video-rotate", "no"},
                                {"access-references", "no"},
                                {"audio-fallback-to-null", "yes"},
                                {"vd-lavc-o", "max_pixels=16777216"},
                                {"demuxer", "lavf"},
                                {"demuxer-lavf-o", loopback_url(path)
                                                       ? "protocol_whitelist=\"file,http\""
                                                       : "protocol_whitelist=file"},
                                {"volume", "50"}};
    for (size_t i = 0; i < sizeof(options) / sizeof(options[0]); ++i) {
        int result = mpv_set_option_string(p->handle, options[i][0], options[i][1]);
        /* Minimal libmpv builds omit scripting entirely. A missing switch that
         * disables that absent feature is already satisfied. Other failures
         * still reject initialization, including the file-only media policy. */
        bool absent_script_option =
            result == MPV_ERROR_OPTION_NOT_FOUND &&
            (!strcmp(options[i][0], "load-scripts") || !strcmp(options[i][0], "ytdl"));
        if (result < 0 && !absent_script_option)
            goto error;
    }
    if (mpv_initialize(p->handle) < 0)
        goto error;
    p->info.volume = p->volume_target = 50;
    p->info.speed = 1;
    const struct {
        const char *name;
        mpv_format format;
    } properties[] = {{"pause", MPV_FORMAT_FLAG},
                      {"mute", MPV_FORMAT_FLAG},
                      {"time-pos", MPV_FORMAT_DOUBLE},
                      {"duration", MPV_FORMAT_DOUBLE},
                      {"volume", MPV_FORMAT_DOUBLE},
                      {"dwidth", MPV_FORMAT_INT64},
                      {"dheight", MPV_FORMAT_INT64},
                      {"current-ao", MPV_FORMAT_STRING},
                      {"speed", MPV_FORMAT_DOUBLE},
                      {"loop-file", MPV_FORMAT_STRING},
                      {"eof-reached", MPV_FORMAT_FLAG},
                      {"hwdec-current", MPV_FORMAT_STRING},
                      {"current-tracks/video/demux-rotation", MPV_FORMAT_INT64}};
    for (size_t i = 0; i < sizeof(properties) / sizeof(properties[0]); ++i)
        if (mpv_observe_property(p->handle, i + 1, properties[i].name, properties[i].format) < 0)
            goto error;
    mpv_render_param parameters[] = {{MPV_RENDER_PARAM_API_TYPE, (void *)MPV_RENDER_API_TYPE_SW},
                                     {MPV_RENDER_PARAM_INVALID, NULL}};
    if (mpv_render_context_create(&p->render, p->handle, parameters) < 0)
        goto error;
    const char *args[] = {"loadfile", path, "replace", NULL};
    if (mpv_command_async(p->handle, 0, args) < 0)
        goto error;
    diagnostic("open hwdec", hardware ? "auto-copy" : "no");
    return p;
error:
    close_player(p);
    return NULL;
}
/* The size is the upright one: a quarter turn exchanges width and height. */
static void report_size(video_player *p)
{
    bool sideways = p->turn == 90 || p->turn == 270;
    p->info.width = sideways ? p->display_height : p->display_width;
    p->info.height = sideways ? p->display_width : p->display_height;
}
static void read_events(video_player *p)
{
    mpv_event *event;
    while ((event = mpv_wait_event(p->handle, 0))->event_id != MPV_EVENT_NONE) {
        if (event->event_id == MPV_EVENT_END_FILE) {
            const mpv_event_end_file *end = event->data;
            p->info.invalid |= end && end->error < 0;
        } else if (event->event_id == MPV_EVENT_PROPERTY_CHANGE) {
            const mpv_event_property *property = event->data;
            if (!property || !property->data)
                continue;
            if (property->format == MPV_FORMAT_FLAG) {
                bool enabled = *(int *)property->data != 0;
                if (event->reply_userdata == PROP_PAUSE)
                    p->info.paused = enabled;
                else if (event->reply_userdata == PROP_MUTE)
                    p->info.muted = enabled;
                else if (event->reply_userdata == PROP_ENDED)
                    p->info.ended = enabled;
            } else if (property->format == MPV_FORMAT_DOUBLE) {
                double value = *(double *)property->data;
                switch (event->reply_userdata) {
                case PROP_POSITION:
                    p->info.position = value;
                    break;
                case PROP_DURATION:
                    p->info.duration = value;
                    break;
                case PROP_VOLUME:
                    p->info.volume = value;
                    break;
                case PROP_SPEED:
                    p->info.speed = value;
                    break;
                }
            } else if (property->format == MPV_FORMAT_INT64) {
                int64_t value = *(int64_t *)property->data;
                int dimension = value > 0 && value <= INT_MAX ? (int)value : 0;
                if (event->reply_userdata == PROP_WIDTH)
                    p->display_width = dimension;
                else if (event->reply_userdata == PROP_HEIGHT)
                    p->display_height = dimension;
                else if (event->reply_userdata == PROP_ROTATION) {
                    /* The file's rotation, reported when its video track is loaded,
                     * before the first frame. Only quarter and half turns apply. */
                    bool turned = value == 90 || value == 180 || value == 270;
                    p->turn = turned ? (int)value : 0;
                }
            } else if (property->format == MPV_FORMAT_STRING &&
                       event->reply_userdata == PROP_AUDIO) {
                const char *ao = *(char **)property->data;
                p->info.audio_missing = ao && !strcmp(ao, "null");
            } else if (property->format == MPV_FORMAT_STRING &&
                       event->reply_userdata == PROP_LOOP) {
                const char *loop = *(char **)property->data;
                p->info.looping = loop && strcmp(loop, "no");
            } else if (property->format == MPV_FORMAT_STRING &&
                       event->reply_userdata == PROP_DECODER) {
                /* "no" for the processor, else the card's interface. */
                const char *decoder = *(char **)property->data;
                diagnostic("decoder hwdec-current", decoder ? decoder : "");
            }
        }
    }
    report_size(p);
}
static void update_player(void *context, const video_controls *controls, video_info *info)
{
    video_player *p = context;
    /* Synchronous client calls on the render thread can wait for that very
     * thread to render. Only consume events and enqueue asynchronous calls. */
    read_events(p);
    if (controls->restart) {
        /* keep-open pauses on the last frame; resuming there would end again. */
        const char *seek[] = {"seek", "0", "absolute+exact", NULL};
        mpv_command_async(p->handle, 0, seek);
        int playing = 0;
        mpv_set_property_async(p->handle, 0, "pause", MPV_FORMAT_FLAG, &playing);
    } else if (controls->pause % 2) {
        const char *args[] = {"cycle", "pause", NULL};
        mpv_command_async(p->handle, 0, args);
    }
    if (controls->loop % 2) {
        const char *args[] = {"cycle-values", "loop-file", "inf", "no", NULL};
        mpv_command_async(p->handle, 0, args);
    }
    if (controls->speed_set) {
        double speed = controls->speed_level;
        if (!(speed >= 0.25))
            speed = 0.25;
        if (speed > 4)
            speed = 4;
        if (mpv_set_property_async(p->handle, 0, "speed", MPV_FORMAT_DOUBLE, &speed) >= 0)
            p->info.speed = speed;
    }
    if (controls->mute % 2) {
        const char *args[] = {"cycle", "mute", NULL};
        mpv_command_async(p->handle, 0, args);
    }
    if (controls->seek_absolute) {
        char position[64];
        snprintf(position, sizeof(position), "%.17g", controls->position);
        const char *args[] = {"seek", position, "absolute+exact", NULL};
        mpv_command_async(p->handle, 0, args);
    }
    if (controls->seek) {
        char amount[32];
        snprintf(amount, sizeof(amount), "%d", controls->seek);
        const char *args[] = {"seek", amount, "relative+exact", NULL};
        mpv_command_async(p->handle, 0, args);
    }
    if (controls->volume_absolute || controls->volume) {
        double level = controls->volume_absolute ? controls->volume_level : p->volume_target;
        level += controls->volume;
        if (!(level >= 0))
            level = 0;
        if (level > 100)
            level = 100;
        /* Retain the requested value across quick key repeats until the
         * corresponding property notification arrives. */
        if (mpv_set_property_async(p->handle, 0, "volume", MPV_FORMAT_DOUBLE, &level) >= 0) {
            p->volume_target = level;
            /* Report the dispatched level right away: the property
             * notification follows one event later. */
            p->info.volume = level;
        }
    }
    *info = p->info;
}
static bool changed_player(void *context)
{
    return (mpv_render_context_update(((video_player *)context)->render) &
            MPV_RENDER_UPDATE_FRAME) != 0;
}
/* Copies the stored sw x sh rgb0 picture, turned clockwise by 90, 180 or 270
 * degrees, into the packed rgb picture: sh x sw when the turn is a quarter. */
static void turn_pixels(const unsigned char *stored, int sw, int sh, unsigned char *rgb, int turn)
{
    int w = turn == 180 ? sw : sh, h = turn == 180 ? sh : sw;
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            int u = turn == 90 ? y : turn == 270 ? sw - 1 - y : sw - 1 - x;
            int v = turn == 90 ? sh - 1 - x : turn == 270 ? x : sh - 1 - y;
            const unsigned char *from = stored + ((size_t)v * (size_t)sw + (size_t)u) * 4;
            memcpy(rgb + ((size_t)y * (size_t)w + (size_t)x) * 3, from, 3);
        }
}
static bool render_player(void *context, unsigned char *rgb, int width, int height)
{
    if (!rgb || width < 1 || height < 1 || (size_t)width > VIDEO_FRAME_PIXELS / (size_t)height)
        return false;
    video_player *p = context;
    /* The frame is rendered as stored, which a quarter turn exchanges with the upright size. */
    int stored_width = p->turn == 90 || p->turn == 270 ? height : width;
    int stored_height = p->turn == 90 || p->turn == 270 ? width : height;
    size_t bytes = (size_t)width * height * 4 + IMAGE_PIXEL_PADDING;
    if (bytes > p->rgba_capacity) {
        unsigned char *rgba = av_mallocz(bytes);
        if (!rgba)
            return false;
        av_free(p->rgba);
        p->rgba = rgba;
        p->rgba_capacity = bytes;
    }
    int dimensions[] = {stored_width, stored_height};
    size_t stride = (size_t)stored_width * 4;
    mpv_render_param params[] = {{MPV_RENDER_PARAM_SW_SIZE, dimensions},
                                 {MPV_RENDER_PARAM_SW_FORMAT, "rgb0"},
                                 {MPV_RENDER_PARAM_SW_STRIDE, &stride},
                                 {MPV_RENDER_PARAM_SW_POINTER, p->rgba},
                                 {MPV_RENDER_PARAM_INVALID, NULL}};
    /* libmpv discourages its slow rgb24 path. Keep its aligned rgb0 surface,
     * then use libswscale's SIMD conversion without a per-frame allocation. */
    if (mpv_render_context_render(p->render, params) < 0)
        return false;
    if (p->turn) {
        turn_pixels(p->rgba, stored_width, stored_height, rgb, p->turn);
        return true;
    }
    p->scale = sws_getCachedContext(p->scale, width, height, AV_PIX_FMT_RGB0, width, height,
                                    AV_PIX_FMT_RGB24, SWS_POINT, NULL, NULL, NULL);
    if (!p->scale)
        return false;
    const uint8_t *source[] = {p->rgba, NULL, NULL, NULL};
    uint8_t *dest[] = {rgb, NULL, NULL, NULL};
    int source_stride[] = {width * 4, 0, 0, 0}, dest_stride[] = {width * 3, 0, 0, 0};
    return sws_scale(p->scale, source, source_stride, 0, height, dest, dest_stride) == height;
}
static void set_wakeup(void *context, void (*callback)(void *), void *data)
{
    video_player *p = context;
    mpv_set_wakeup_callback(p->handle, callback, data);
    mpv_render_context_set_update_callback(p->render, callback, data);
}
G_MODULE_EXPORT const video_player_api *papo_video_backend(unsigned abi, size_t size)
{
    if (abi != PAPO_MEDIA_BACKEND_ABI || size != sizeof(video_player_api))
        return NULL;
    static const video_player_api api = {PAPO_MEDIA_BACKEND_ABI,
                                         sizeof(video_player_api),
                                         sizeof(video_controls),
                                         sizeof(video_info),
                                         open_player,
                                         close_player,
                                         update_player,
                                         changed_player,
                                         render_player,
                                         set_wakeup};
    return &api;
}
