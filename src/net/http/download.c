#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include "net/http/download.h"
#include "app/test_sync.h"
#include "model/text/translation.h"
#include "net/rate_limit.h"
#include "platform/runtime.h"
#include <errno.h>
#include <glib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

struct media_download {
    auth_client *auth;
    CURLM *multi;
    CURL *easy;
    FILE *file;
    char *directory, *path;
    char id[65], mime[80];
    auth_media_kind kind;
    media_state state;
    size_t bytes, limit, total;
    uint64_t generation;
    unsigned retry_after;
    long status;
    bool attached, overflow, video, public_avatar, raw, svg, json;
    const char *error;
};
int media_download_temp(media_download *m, char **path)
{
    if (!m || !path)
        return -1;
    *path = NULL;
    size_t length = strlen(m->directory) + 20;
    char *name = malloc(length);
    if (!name)
        return -1;
    snprintf(name, length, "%s/blob-XXXXXX", m->directory);
    int fd = papo_mkstemp(name);
    if (fd < 0) {
        free(name);
        return -1;
    }
    *path = name;
    return fd;
}
static void release_transfer(media_download *m)
{
    if (m->attached)
        curl_multi_remove_handle(m->multi, m->easy);
    m->attached = false;
    curl_easy_cleanup(m->easy);
    m->easy = NULL;
    if (m->file)
        fclose(m->file);
    m->file = NULL;
}
void media_download_cancel(media_download *m)
{
    if (!m)
        return;
    release_transfer(m);
    if (m->path) {
        unlink(m->path);
        free(m->path);
        m->path = NULL;
    }
    m->state = MEDIA_IDLE;
    m->bytes = 0;
    m->total = 0;
}
/* The test executable waits for a download while it runs or can start: a waiting one starts
 * once its account's own request ended and the budget gives it a turn soon. Until then it waits
 * for that request, which counts by itself. A video keeps downloading while it plays: a test
 * streaming one holds it with MockServer.withhold(). */
static unsigned sync_requests(const void *object)
{
    const media_download *m = object;
    return m->state == MEDIA_DOWNLOADING ||
           (m->state == MEDIA_WAITING && !auth_busy(m->auth) && net_rate_admits_soon());
}
media_download *media_download_create(auth_client *auth)
{
    media_download *m = calloc(1, sizeof(*m));
    if (!m)
        return NULL;
    m->auth = auth;
    const char *tmp = g_get_tmp_dir();
    size_t length = strlen(tmp) + 32;
    m->directory = malloc(length);
    m->multi = curl_multi_init();
    if (!m->directory || !m->multi)
        goto error;
    snprintf(m->directory, length, "%s/papo-media-XXXXXX", tmp);
    if (!papo_mkdtemp(m->directory))
        goto error;
    test_sync_watch(m, sync_requests, NULL);
    return m;
error:
    curl_multi_cleanup(m->multi);
    free(m->directory);
    free(m);
    return NULL;
}
void media_download_destroy(media_download *m)
{
    if (!m)
        return;
    test_sync_forget(m);
    media_download_cancel(m);
    curl_multi_cleanup(m->multi);
    rmdir(m->directory);
    free(m->directory);
    free(m);
}
static size_t receive(char *data, size_t size, size_t count, void *context)
{
    media_download *m = context;
    if (size && count > SIZE_MAX / size)
        return 0;
    size_t bytes = size * count;
    if (bytes > m->limit - m->bytes) {
        m->overflow = true;
        return 0;
    }
    if (fwrite(data, 1, bytes, m->file) != bytes)
        return 0;
    m->bytes += bytes;
    return bytes;
}
static size_t header(char *data, size_t size, size_t count, void *context)
{
    media_download *m = context;
    if (size && count > SIZE_MAX / size)
        return 0;
    size_t bytes = size * count;
    if (bytes >= 5 && !strncasecmp(data, "HTTP/", 5))
        m->retry_after = PAPO_RATE_DEFAULT_COOLDOWN_SECONDS;
    if (bytes > 12 && !strncasecmp(data, "Retry-After:", 12))
        m->retry_after = net_rate_retry_after(data + 12, bytes - 12);
    return bytes;
}
static bool begin_request(media_download *m, CURL *easy, auth_media_kind kind, bool video,
                          bool avatar)
{
    media_download_cancel(m);
    m->easy = easy;
    if (!m->easy)
        return false;
    m->kind = kind;
    m->video = video;
    m->public_avatar = avatar;
    m->raw = m->svg = m->json = false;
    m->generation = auth_context_generation(m->auth);
    m->limit = avatar                     ? MEDIA_AVATAR_LIMIT
               : kind == AUTH_MEDIA_EMBED ? MEDIA_EMBED_LIMIT
               : video                    ? MEDIA_VIDEO_LIMIT
                                          : MEDIA_IMAGE_LIMIT;
    m->overflow = false;
    m->status = 0;
    m->mime[0] = 0;
    m->error = NULL;
    int fd = media_download_temp(m, &m->path);
    if (fd < 0 || !(m->file = fdopen(fd, "wb"))) {
        if (fd >= 0)
            close(fd);
        media_download_cancel(m);
        return false;
    }
    /* A progressive reader serves the file while the transfer is still
     * running, so every written chunk must reach the file immediately. */
    setvbuf(m->file, NULL, _IONBF, 0);
    if (curl_easy_setopt(m->easy, CURLOPT_WRITEFUNCTION, receive) != CURLE_OK ||
        curl_easy_setopt(m->easy, CURLOPT_WRITEDATA, m) != CURLE_OK ||
        curl_easy_setopt(m->easy, CURLOPT_HEADERFUNCTION, header) != CURLE_OK ||
        curl_easy_setopt(m->easy, CURLOPT_HEADERDATA, m) != CURLE_OK ||
        curl_easy_setopt(m->easy, CURLOPT_MAXFILESIZE_LARGE, (curl_off_t)m->limit) != CURLE_OK) {
        media_download_cancel(m);
        return false;
    }
    m->state = MEDIA_WAITING;
    return true;
}
bool media_download_request(media_download *m, auth_media_kind kind, const char *id, bool video)
{
    if (!m || !auth_has_session(m->auth) || !id ||
        strlen(id) != (kind == AUTH_MEDIA_CONTENT ? 64U : 36U))
        return false;
    return begin_request(m, auth_media_easy(m->auth, kind, id), kind, video, false);
}
bool media_download_svg_request(media_download *m, const char *id)
{
    if (!m || !auth_has_session(m->auth) || !id || strlen(id) != 36U)
        return false;
    if (!begin_request(m, auth_media_easy(m->auth, AUTH_MEDIA_ATTACHMENT, id),
                       AUTH_MEDIA_ATTACHMENT, false, false))
        return false;
    m->svg = true;
    return true;
}
bool media_download_file_request(media_download *m, const char *id)
{
    if (!m || !auth_has_session(m->auth) || !id || strlen(id) != 36U)
        return false;
    if (!begin_request(m, auth_media_easy(m->auth, AUTH_MEDIA_ATTACHMENT, id),
                       AUTH_MEDIA_ATTACHMENT, false, false))
        return false;
    m->raw = true;
    m->limit = MEDIA_FILE_LIMIT;
    curl_easy_setopt(m->easy, CURLOPT_MAXFILESIZE_LARGE, (curl_off_t)m->limit);
    return true;
}
bool media_download_avatar_request(media_download *m, const char *reference)
{
    if (!m)
        return false;
    return begin_request(m, auth_avatar_easy(m->auth, reference), AUTH_MEDIA_ATTACHMENT, false,
                         true);
}
bool media_download_json_request(media_download *m, const char *url)
{
    if (!m || !begin_request(m, auth_avatar_easy(m->auth, url), AUTH_MEDIA_ATTACHMENT, false, true))
        return false;
    m->json = true;
    m->limit = MEDIA_JSON_LIMIT;
    if (curl_easy_setopt(m->easy, CURLOPT_MAXFILESIZE_LARGE, (curl_off_t)m->limit) != CURLE_OK) {
        media_download_cancel(m);
        return false;
    }
    return true;
}
/* The embed relay keeps the documented allowlist. An attachment carries the
 * type the server detected from the file's magic bytes, which recognizes only
 * a few containers; the remaining videos and sounds are served as a generic
 * binary type and the decoder decides whether the bytes are playable. Audio
 * attachments share this player download. */
static bool video_type(const media_download *m)
{
    if (m->kind == AUTH_MEDIA_VIDEO)
        return !strcmp(m->mime, "video/mp4") || !strcmp(m->mime, "video/webm") ||
               !strcmp(m->mime, "video/ogg");
    return g_str_has_prefix(m->mime, "video/") || g_str_has_prefix(m->mime, "audio/") ||
           !strcmp(m->mime, "application/octet-stream") || !strcmp(m->mime, "application/ogg");
}
/* Go's content sniffing reports SVG text as XML, plain text or HTML, and a
 * compressed .svgz as gzip; image/svg+xml covers servers that name it. */
static bool svg_type(const media_download *m)
{
    static const char *const types[] = {
        "image/svg+xml", "text/xml",         "application/xml",    "text/plain",
        "text/html",     "application/gzip", "application/x-gzip", "application/octet-stream"};
    for (size_t i = 0; i < sizeof(types) / sizeof(*types); ++i)
        if (!g_ascii_strcasecmp(m->mime, types[i]))
            return true;
    return false;
}
static void finish(media_download *m, CURLcode result)
{
    curl_easy_getinfo(m->easy, CURLINFO_RESPONSE_CODE, &m->status);
    char *mime = NULL;
    curl_easy_getinfo(m->easy, CURLINFO_CONTENT_TYPE, &mime);
    if (mime) {
        size_t n = strcspn(mime, "; \r\n");
        if (n < sizeof(m->mime)) {
            memcpy(m->mime, mime, n);
            m->mime[n] = 0;
        }
    }
    bool written = m->file && fflush(m->file) == 0 && !ferror(m->file);
    release_transfer(m);
    bool type = m->raw                                   ? true
                : m->svg                                 ? svg_type(m)
                : m->json || m->kind == AUTH_MEDIA_EMBED ? !strcmp(m->mime, "application/json")
                : m->video ? video_type(m)
                           : (!strcmp(m->mime, "image/png") || !strcmp(m->mime, "image/jpeg") ||
                              !strcmp(m->mime, "image/webp") || !strcmp(m->mime, "image/gif"));
    if (result == CURLE_OK && m->status == 200 && written && type && m->bytes) {
        m->state = MEDIA_READY;
        return;
    }
    if (m->status == 429) {
        net_rate_defer(m->retry_after);
        m->error = _("Limite de requisições. Aguarde e tente novamente.");
    } else if (m->status == 401) {
        m->error = _("Sessão rejeitada. Aguarde a revalidação e tente novamente.");
        if (!m->public_avatar && !auth_busy(m->auth))
            auth_refresh(m->auth);
    } else if (m->status == 403 || m->status == 404)
        m->error = _("Mídia indisponível ou sem permissão.");
    else if (m->overflow || result == CURLE_FILESIZE_EXCEEDED)
        m->error = _("Mídia excede o limite de tamanho.");
    else if (result == CURLE_PEER_FAILED_VERIFICATION)
        m->error = _("Certificado TLS da mídia não é confiável.");
    else if (result == CURLE_OK && !type)
        m->error = _("Formato de mídia não suportado.");
    else
        m->error = _("Não foi possível carregar a mídia. Tente novamente.");
    if (m->path) {
        unlink(m->path);
        free(m->path);
        m->path = NULL;
    }
    m->state = MEDIA_FAILED;
}
bool media_download_poll(media_download *m)
{
    if (!m || (m->state != MEDIA_WAITING && m->state != MEDIA_DOWNLOADING))
        return false;
    if (m->generation != auth_context_generation(m->auth) || !auth_has_session(m->auth)) {
        media_download_cancel(m);
        return true;
    }
    if (m->state == MEDIA_WAITING) {
        if (auth_busy(m->auth))
            return false;
        int admitted = net_rate_try_acquire();
        if (!admitted)
            return false;
        if (admitted < 0 || curl_multi_add_handle(m->multi, m->easy) != CURLM_OK) {
            finish(m, CURLE_FAILED_INIT);
            return true;
        }
        m->attached = true;
        m->state = MEDIA_DOWNLOADING;
    }
    size_t before = m->bytes;
    int running, remaining;
    if (curl_multi_perform(m->multi, &running) != CURLM_OK) {
        finish(m, CURLE_RECV_ERROR);
        return true;
    }
    if (!m->total) {
        curl_off_t length = -1;
        if (curl_easy_getinfo(m->easy, CURLINFO_CONTENT_LENGTH_DOWNLOAD_T, &length) == CURLE_OK &&
            length > 0)
            m->total = (size_t)length;
    }
    CURLMsg *message;
    while ((message = curl_multi_info_read(m->multi, &remaining)))
        if (message->msg == CURLMSG_DONE) {
            finish(m, message->data.result);
            return true;
        }
    return before != m->bytes;
}
media_state media_download_state(const media_download *m)
{
    return m ? m->state : MEDIA_FAILED;
}
size_t media_download_bytes(const media_download *m)
{
    return m ? m->bytes : 0;
}
/* Borrowed private temporary path while the transfer owns it. */
const char *media_download_path(const media_download *m)
{
    return m && m->path && (m->state == MEDIA_WAITING || m->state == MEDIA_DOWNLOADING) ? m->path
                                                                                        : NULL;
}
/* Expected body length announced by the response, or zero when unknown. */
size_t media_download_total(const media_download *m)
{
    return m ? m->total : 0;
}
const char *media_download_error(const media_download *m)
{
    return m && m->error ? m->error : _("Mídia indisponível.");
}
const char *media_download_mime(const media_download *m)
{
    return m ? m->mime : "";
}
uint64_t media_download_generation(const media_download *m)
{
    return m ? m->generation : 0;
}
long media_download_http_status(const media_download *m)
{
    return m ? m->status : 0;
}
char *media_download_take_file(media_download *m)
{
    if (!m || m->state != MEDIA_READY)
        return NULL;
    char *path = m->path;
    m->path = NULL;
    m->state = MEDIA_IDLE;
    return path;
}
