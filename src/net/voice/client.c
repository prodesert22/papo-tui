#include "net/voice/client.h"
#include "model/text/translation.h"
#include "net/clock.h"
#include "net/voice/audio.h"
#include <glib.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
struct voice_client {
    auth_client *auth;
    voice_audio *audio;
    json_t *rooms, *speakers, *mutes, *shares, *devices, *ice, *early_remote, *early_local,
        *outgoing;
    voice_state state;
    uint64_t context, ws_epoch, epoch, revision, deadline, token_time, speaking_until, polled_at;
    double tokens, rms, peak;
    bool server_muted, requested_muted, remote_description, local_description, engine, speaking;
    /* The instance reported screen_audio in a voice state, so it routes the
     * screen-share audio on its own track (papo-backend#49). */
    bool screen_audio_reported;
    char channel[37], next_channel[37], notice[192], pending[37];
    uint64_t pending_until;
    /* Watching a screen (see watch_poll). watch_target is the publisher the
     * application asked for, watch_server the one subscribed on the server;
     * watched lists everyone subscribed during the call, for a resync. */
    char watch_target[37], watch_server[37];
    bool watch_live;
    int watch_op, watch_slot;
    /* papo-backend#57: the server's name for this entry into the call, from
     * voice_joined; the events meant for it carry it. Empty before it is
     * known and with instances that name none. */
    char peer[65];
    /* The last voice_video_routes applied: its revision and, for each slot,
     * the publisher whose screen it carries and the route its packets are
     * stamped with (0 for none). routes_known once one came: the watched
     * slot is then the one its route names, and the worker lets through only
     * that route (routes_sent, told once routes_told). */
    bool routes_known, routes_told;
    uint64_t routes_revision;
    char route_user[VOICE_VIDEO_SLOTS][37];
    uint32_t route_id[VOICE_VIDEO_SLOTS], routes_sent[VOICE_VIDEO_SLOTS];
    unsigned watch_attempts;
    uint64_t watch_until, watch_next, watch_generation, watch_seen[VOICE_VIDEO_SLOTS];
    voice_watch_state watch_state;
    /* Listening to the watched screen's audio (see listen_poll):
     * listen_target is asked for, listen_server subscribed on the server. */
    char listen_target[37], listen_server[37];
    int listen_op;
    unsigned listen_attempts;
    /* listen_refused: until then, a refusal while no picture operation is
     * pending answers the last screen-audio request; servers far away answer
     * after the settling time, and an unclaimed refusal ends the call. */
    uint64_t listen_until, listen_next, listen_refused;
    json_t *watched;
    /* Sharing the screen (see share_poll). share_announced: the server was
     * told of the current step; share_started: it was told of a start, so a
     * stop is owed; share_capturing: the worker was asked to capture;
     * share_offered: the step's offer went out. offer_pending: an offer of
     * ours awaits its answer, and the next step waits for it. */
    voice_share_state share_state;
    voice_share_request share_request;
    bool share_announced, share_started, share_capturing, share_offered, offer_pending;
    uint64_t share_until, share_preview_due;
    char share_notice[192];
    /* From the worker: the coders present and the server's answer. */
    bool encode_vp8, encode_vp9, encode_h264;
    bool capture_x11, capture_test, capture_portal, capture_windows, capture_macos, capture_audio;
    bool decode_vp8, decode_vp9, decode_h264;
    char video_codec[16];
    unsigned video_slots;
    /* PAPO_VOICE_FAKE_MEDIA: the synthetic frame of the subscribed screen. */
    voice_frame *fake;
    uint64_t fake_revision, fake_due;
    int fake_width, fake_height;
};
/* One subscription operation at a time: the server limits them, and a slot it
 * frees is reused cleanly only once the previous publisher's packets stop. */
enum { WATCH_NONE, WATCH_UNSUBSCRIBING, WATCH_SUBSCRIBING };
#define WATCH_SETTLE_MS 300
#define WATCH_FRAME_MS 4000
#define WATCH_ATTEMPTS 3
#define WATCHED_LIMIT 16
static GList *clients;
static voice_client *active, *next_call, *tester;
static audio_config settings;
static bool configured, microphone = true, output = true, pressed;
/* Shared screens' audio plays unless silenced; it lasts for the process. */
static bool screen_output = true;
static const char *str(const json_t *o, const char *key)
{
    const char *s = json_string_value(json_object_get(o, key));
    return s ? s : "";
}
bool voice_available(void)
{
    return true;
}
static bool uuid(const char *id)
{
    if (!id || strlen(id) != 36)
        return false;
    for (size_t i = 0; i < 36; ++i)
        if (i == 8 || i == 13 || i == 18 || i == 23 ? id[i] != '-' : !g_ascii_isxdigit(id[i]))
            return false;
    return true;
}
static bool includes(const json_t *ids, const char *id)
{
    size_t i;
    json_t *value;
    json_array_foreach(ids, i, value) if (json_is_string(value) &&
                                          !strcmp(json_string_value(value), id)) return true;
    return false;
}
static void remove_id(json_t *ids, const char *id)
{
    for (size_t i = json_array_size(ids); i > 0; --i)
        if (!strcmp(json_string_value(json_array_get(ids, i - 1)), id))
            json_array_remove(ids, i - 1);
}
static bool member(voice_client *v, const char *channel, const char *user, bool add)
{
    if (!uuid(channel) || !uuid(user))
        return false;
    json_t *ids = json_object_get(v->rooms, channel);
    if (!ids && add) {
        if (json_object_size(v->rooms) >= 2048 ||
            json_object_set_new(v->rooms, channel, json_array()) < 0)
            return false;
        ids = json_object_get(v->rooms, channel);
    }
    if (add && !includes(ids, user))
        return json_array_size(ids) < 4096 && json_array_append_new(ids, json_string(user)) == 0;
    if (!add) {
        remove_id(ids, user);
        remove_id(json_object_get(v->speakers, channel), user);
        json_t *mutes = json_object_get(v->mutes, channel);
        if (mutes)
            json_object_del(mutes, user);
        json_t *shares = json_object_get(v->shares, channel);
        if (shares)
            json_object_del(shares, user);
    }
    return true;
}
/* Channel -> user -> bool. A missing entry means the server has not reported
 * that member's microphone state yet, which is different from unmuted. */
static bool set_mute(voice_client *v, const char *channel, const char *user, bool muted)
{
    if (!uuid(channel) || !uuid(user))
        return false;
    json_t *users = json_object_get(v->mutes, channel);
    if (!users) {
        if (json_object_size(v->mutes) >= 2048 ||
            json_object_set_new(v->mutes, channel, json_object()) < 0)
            return false;
        users = json_object_get(v->mutes, channel);
    }
    if (json_object_size(users) >= 4096 && !json_object_get(users, user))
        return false;
    return json_object_set(users, user, muted ? json_true() : json_false()) == 0;
}
/* Channel -> user -> SHARE_* bits, only for members that reported them. */
#define SHARE_SCREEN 1
#define SHARE_AUDIO 2
static bool set_share(voice_client *v, const char *channel, const char *user, const json_t *state)
{
    const json_t *screen = json_object_get(state, "screen_sharing"),
                 *audio = json_object_get(state, "screen_audio");
    if (!json_is_boolean(screen) && !json_is_boolean(audio))
        return true;
    if (!uuid(channel) || !uuid(user))
        return false;
    json_t *users = json_object_get(v->shares, channel);
    if (!users) {
        if (json_object_size(v->shares) >= 2048 ||
            json_object_set_new(v->shares, channel, json_object()) < 0)
            return false;
        users = json_object_get(v->shares, channel);
    }
    if (json_object_size(users) >= 4096 && !json_object_get(users, user))
        return false;
    json_int_t bits = json_integer_value(json_object_get(users, user));
    if (json_is_boolean(screen))
        bits = json_is_true(screen) ? bits | SHARE_SCREEN : bits & ~SHARE_SCREEN;
    if (json_is_boolean(audio)) {
        bits = json_is_true(audio) ? bits | SHARE_AUDIO : bits & ~SHARE_AUDIO;
        v->screen_audio_reported = true;
    }
    return json_object_set_new(users, user, json_integer(bits)) == 0;
}
/* Keeps only entries of members still listed in their room. */
static void prune_states(voice_client *v, json_t **map)
{
    json_t *mutes = json_object();
    if (!mutes)
        return;
    const char *channel;
    json_t *users;
    json_object_foreach(*map, channel, users)
    {
        json_t *room = json_object_get(v->rooms, channel);
        if (!json_is_array(room))
            continue;
        json_t *kept = json_object();
        if (!kept) {
            json_decref(mutes);
            return;
        }
        const char *user;
        json_t *muted;
        json_object_foreach(users, user, muted) if (includes(room, user) &&
                                                    json_object_set(kept, user, muted) < 0)
        {
            json_decref(kept);
            json_decref(mutes);
            return;
        }
        if (json_object_size(kept))
            json_object_set_new(mutes, channel, kept);
        else
            json_decref(kept);
    }
    json_decref(*map);
    *map = mutes;
}
static bool send_event(voice_client *v, json_t *event)
{
    if (!event)
        return false;
    const json_t *muted = json_object_get(event, "muted");
    voice_audio_diagnostic("ws out %s muted=%s", str(event, "type"),
                           json_is_boolean(muted) ? (json_is_true(muted) ? "true" : "false") : "-");
    bool result = json_array_size(v->outgoing) < 128 &&
                  json_object_set_new(event, "channel_id", json_string(v->channel)) == 0 &&
                  json_array_append(v->outgoing, event) == 0;
    json_decref(event);
    return result;
}
/* Tests only: with PAPO_VOICE_FAKE_MEDIA the call connects without WebRTC or
 * audio devices, and a subscribed screen yields synthetic frames of a colour
 * picked by its publisher, so terminal tests drive the screen views against a
 * mock server. The decoding path has its own integration test. */
static bool fake_media(void)
{
    static int set = -1;
    if (set < 0)
        set = g_getenv("PAPO_VOICE_FAKE_MEDIA") != NULL;
    return set == 1;
}
static void fake_drop(voice_client *v)
{
    voice_frame_free(v->fake);
    v->fake = NULL;
}
/* The slot synthetic frames come on: the one the routes name, else the first. */
static int fake_slot(const voice_client *v)
{
    return v->routes_known && v->watch_slot >= 0 ? v->watch_slot : 0;
}
static void fake_frame(voice_client *v, uint64_t now)
{
    if (!fake_media() || !*v->watch_server || v->watch_op == WATCH_UNSUBSCRIBING ||
        now < v->fake_due)
        return;
    static const unsigned char palette[][3] = {{220, 40, 40},  {40, 200, 60},  {40, 80, 220},
                                               {230, 200, 40}, {200, 40, 200}, {40, 200, 200}};
    unsigned hash = 0;
    for (const char *c = v->watch_server; *c; ++c)
        hash = hash * 31 + (unsigned char)*c;
    const unsigned char *rgb = palette[hash % 6];
    int width = v->fake_width > 0 ? v->fake_width & ~1 : 320,
        height = v->fake_height > 0 ? v->fake_height & ~1 : 180;
    voice_frame *frame = g_try_new0(voice_frame, 1);
    unsigned char *pixels = frame ? g_try_malloc((gsize)width * height * 3) : NULL;
    if (!pixels) {
        g_free(frame);
        return;
    }
    for (gsize i = 0; i < (gsize)width * height; ++i)
        memcpy(pixels + i * 3, rgb, 3);
    /* A white band moves across with each frame: live pictures change. */
    int band = MAX(2, width / 8),
        left = (int)((v->fake_revision * (unsigned)band / 2) % (unsigned)MAX(1, width - band));
    for (int y = 0; y < height; ++y)
        memset(pixels + ((gsize)y * width + left) * 3, 255, (gsize)band * 3);
    *frame = (voice_frame){.width = width,
                           .height = height,
                           .slot = (unsigned)fake_slot(v),
                           .generation = v->watch_generation,
                           .rgb = pixels};
    fake_drop(v);
    v->fake = frame;
    ++v->fake_revision;
    v->fake_due = now + 100;
}
static uint64_t frame_revision(voice_client *v, unsigned slot)
{
    return fake_media() ? ((int)slot == fake_slot(v) ? v->fake_revision : 0)
                        : voice_audio_frame_revision(v->audio, slot);
}
/* The call that carried the subscriptions is gone with them. */
static void watch_reset(voice_client *v)
{
    bool changed = *v->watch_target || v->watch_state != VOICE_WATCH_IDLE;
    v->watch_target[0] = v->watch_server[0] = 0;
    v->watch_op = WATCH_NONE;
    v->watch_slot = -1;
    v->watch_attempts = 0;
    v->watch_until = v->watch_next = 0;
    v->watch_state = VOICE_WATCH_IDLE;
    v->listen_target[0] = v->listen_server[0] = 0;
    v->listen_op = WATCH_NONE;
    v->listen_attempts = 0;
    v->listen_until = v->listen_next = v->listen_refused = 0;
    v->video_codec[0] = 0;
    v->video_slots = 0;
    v->routes_known = v->routes_told = false;
    v->routes_revision = 0;
    memset(v->route_user, 0, sizeof(v->route_user));
    memset(v->route_id, 0, sizeof(v->route_id));
    memset(v->routes_sent, 0, sizeof(v->routes_sent));
    changed |= v->share_state != VOICE_SHARE_IDLE;
    v->share_state = VOICE_SHARE_IDLE;
    v->share_announced = v->share_started = v->share_capturing = v->share_offered = false;
    v->offer_pending = false;
    json_array_clear(v->watched);
    fake_drop(v);
    if (changed)
        ++v->revision;
}
static void stop_engine(voice_client *v)
{
    watch_reset(v);
    voice_audio_stop(v->audio);
    v->engine = false;
    ++v->epoch;
    v->rms = v->peak = -120;
    v->speaking = false;
    v->speaking_until = 0;
    v->remote_description = v->local_description = false;
    json_array_clear(v->early_local);
    json_array_clear(v->early_remote);
    if (tester == v)
        tester = NULL;
    pressed = false;
}
static void idle(voice_client *v)
{
    stop_engine(v);
    v->state = VOICE_IDLE;
    v->deadline = 0;
    v->channel[0] = 0;
    v->peer[0] = 0;
    v->pending[0] = 0;
    v->pending_until = 0;
    json_array_clear(v->outgoing);
    json_decref(v->ice);
    v->ice = NULL;
    if (active == v)
        active = NULL;
    ++v->revision;
}
static void fail(voice_client *v, const char *notice)
{
    bool joined =
        v->state == VOICE_JOINING || v->state == VOICE_NEGOTIATING || v->state == VOICE_CONNECTED;
    bool leaving = v->state == VOICE_LEAVING;
    json_array_clear(v->outgoing);
    stop_engine(v);
    if (joined && send_event(v, json_pack("{s:s}", "type", "voice_leave"))) {
        uint64_t now = 0;
        net_now_ms(&now);
        v->state = VOICE_LEAVING;
        v->deadline = now + 5000;
    } else {
        if (joined || leaving)
            auth_recover_ws(v->auth);
        v->state = VOICE_FAILED;
        v->deadline = 0;
        if (active == v)
            active = NULL;
    }
    snprintf(v->notice, sizeof(v->notice), "%s", notice);
    v->pending[0] = 0;
    v->pending_until = 0;
    next_call = NULL;
    ++v->revision;
}
voice_client *voice_create(auth_client *auth)
{
    voice_client *v = g_try_new0(voice_client, 1);
    if (!v)
        return NULL;
    if (!configured) {
        audio_config_default(&settings);
        configured = true;
    }
    v->auth = auth;
    v->audio = voice_audio_create();
    v->rooms = json_object();
    v->speakers = json_object();
    v->mutes = json_object();
    v->shares = json_object();
    v->watched = json_array();
    v->watch_slot = -1;
    v->devices = json_array();
    v->early_local = json_array();
    v->early_remote = json_array();
    v->outgoing = json_array();
    v->tokens = 20;
    v->rms = v->peak = -120;
    v->context = auth_context_generation(auth);
    v->ws_epoch = auth_ws_epoch(auth);
    if (!v->audio || !v->rooms || !v->speakers || !v->mutes || !v->shares || !v->watched ||
        !v->devices || !v->early_local || !v->early_remote || !v->outgoing) {
        voice_destroy(v);
        return NULL;
    }
    clients = g_list_prepend(clients, v);
    return v;
}
void voice_destroy(voice_client *v)
{
    if (!v)
        return;
    if (active == v) {
        json_t *event = json_pack("{s:s,s:s}", "type", "voice_leave", "channel_id", v->channel);
        if (event)
            auth_send_event(v->auth, event);
        json_decref(event);
        active = NULL;
    }
    if (next_call == v)
        next_call = NULL;
    if (tester == v)
        tester = NULL;
    clients = g_list_remove(clients, v);
    voice_audio_destroy(v->audio);
    json_decref(v->rooms);
    json_decref(v->speakers);
    json_decref(v->mutes);
    json_decref(v->shares);
    json_decref(v->watched);
    fake_drop(v);
    json_decref(v->devices);
    json_decref(v->ice);
    json_decref(v->early_local);
    json_decref(v->early_remote);
    json_decref(v->outgoing);
    g_free(v);
}
void voice_configure(const audio_config *config)
{
    if (!audio_config_valid(config))
        return;
    settings = *config;
    configured = true;
    pressed = false;
    for (GList *item = clients; item; item = item->next) {
        voice_client *v = item->data;
        voice_audio_transmit(v->audio, false);
        if (v->engine)
            voice_audio_configure(v->audio, config, tester == v);
        ++v->revision;
    }
}
/* The realtime connection and the permission snapshot may still be loading
 * when the member opens a voice channel. Those answers are not final: keep
 * the request and retry for a short while instead of denying the call. */
static bool postpone(voice_client *v, const char *channel)
{
    snprintf(v->pending, sizeof(v->pending), "%s", channel);
    uint64_t now = 0;
    net_now_ms(&now);
    v->pending_until = now + 10000;
    snprintf(v->notice, sizeof(v->notice), _("Entrando na chamada de voz…"));
    ++v->revision;
    return false;
}
static bool begin(voice_client *v, const char *channel)
{
    permission_decision decision =
        permissions_channel(auth_permissions(v->auth), channel, PERMISSION_CONNECT_VOICE);
    if (!auth_has_session(v->auth) || decision == PERMISSION_DENIED) {
        snprintf(v->notice, sizeof(v->notice), _("Voz indisponível ou sem permissão de conexão."));
        v->pending[0] = 0;
        v->pending_until = 0;
        ++v->revision;
        return false;
    }
    if (auth_ws_state(v->auth) != WS_OPEN || decision != PERMISSION_ALLOWED)
        return postpone(v, channel);
    if (tester)
        voice_test(tester, false);
    stop_engine(v);
    json_array_clear(v->outgoing);
    v->state = VOICE_ICE;
    snprintf(v->channel, sizeof(v->channel), "%s", channel);
    v->peer[0] = 0;
    v->pending[0] = 0;
    v->pending_until = 0;
    v->context = auth_context_generation(v->auth);
    v->ws_epoch = auth_ws_epoch(v->auth);
    v->notice[0] = 0;
    uint64_t now = 0;
    net_now_ms(&now);
    v->deadline = now + 30000;
    active = v;
    ++v->revision;
    return true;
}
bool voice_join(voice_client *v, const char *channel)
{
    if (!v || !uuid(channel))
        return false;
    if (active && active == v && !strcmp(v->channel, channel) && v->state != VOICE_LEAVING)
        return true;
    if (!active && *v->pending && !strcmp(v->pending, channel))
        return true;
    if (active) {
        snprintf(v->next_channel, sizeof(v->next_channel), "%s", channel);
        next_call = v;
        voice_leave(active);
        return true;
    }
    return begin(v, channel);
}
void voice_leave(voice_client *v)
{
    if (!v)
        return;
    if (*v->pending && v->state == VOICE_IDLE) {
        v->pending[0] = 0;
        v->pending_until = 0;
        v->notice[0] = 0;
        ++v->revision;
        return;
    }
    if (v->state == VOICE_IDLE || v->state == VOICE_FAILED || v->state == VOICE_LEAVING)
        return;
    if (v->state == VOICE_ICE) {
        idle(v);
        return;
    }
    stop_engine(v);
    json_array_clear(v->outgoing);
    if (!send_event(v, json_pack("{s:s}", "type", "voice_leave"))) {
        fail(v, _("Não foi possível solicitar a saída da chamada."));
        return;
    }
    v->state = VOICE_LEAVING;
    uint64_t now = 0;
    net_now_ms(&now);
    v->deadline = now + 5000;
    ++v->revision;
}
bool voice_wants_ice(const voice_client *v)
{
    return v && v->state == VOICE_ICE;
}
void voice_ice_response(voice_client *v, const json_t *body, long status, uint64_t generation)
{
    if (!v || v->state != VOICE_ICE || generation != v->context)
        return;
    const json_t *servers = json_object_get(body, "ice_servers");
    if (status != 200 || !json_is_array(servers) || json_array_size(servers) > 32) {
        fail(v, _("Não foi possível obter STUN/TURN. Entre novamente na chamada para tentar."));
        return;
    }
    json_decref(v->ice);
    v->ice = json_deep_copy(servers);
    if (!v->ice || !send_event(v, json_pack("{s:s}", "type", "voice_join"))) {
        fail(v, _("Não foi possível iniciar a chamada."));
        return;
    }
    v->state = VOICE_JOINING;
    ++v->revision;
}
static bool watch_send(voice_client *v, const char *type, const char *publisher)
{
    return send_event(
        v, json_pack("{s:s,s:s,s:s}", "type", type, "publisher_id", publisher, "kind", "screen"));
}
static uint64_t watch_backoff(unsigned attempts)
{
    return 1000ULL << MIN(attempts, 3U);
}
/* Frames appeared where no subscription should be: the server kept one of
 * an earlier watch. Release everyone subscribed during the call but the one
 * being watched. */
static void watch_resync(voice_client *v)
{
    for (size_t i = json_array_size(v->watched); i > 0; --i) {
        const char *publisher = json_string_value(json_array_get(v->watched, i - 1));
        if (publisher && strcmp(publisher, v->watch_server)) {
            watch_send(v, "track_unsubscribe", publisher);
            json_array_remove(v->watched, i - 1);
        }
    }
    voice_audio_diagnostic("screen watch resync");
}
/* A failed attempt waits longer each time and stops after a few. */
static void watch_failed(voice_client *v, uint64_t now)
{
    v->watch_server[0] = 0;
    v->watch_op = WATCH_NONE;
    v->watch_slot = -1;
    ++v->watch_attempts;
    v->watch_next = now + watch_backoff(v->watch_attempts);
    v->watch_state = v->watch_attempts >= WATCH_ATTEMPTS ? VOICE_WATCH_FAILED : VOICE_WATCH_WAITING;
    ++v->revision;
}
/* Errors of a subscription are answers to it: the call goes on. */
/* Sharing the screen. The server must hear screen_share_start before the
 * offer that adds the video line, and screen_share_stop before the one that
 * sets it inactive; both travel in order on the outgoing queue, the offer
 * after the worker makes it. Only one offer of ours is ever unanswered: a
 * step waits for the previous answer. A share that ends by itself (capture
 * failure, refusal, no confirmation) goes through the same stop, which is
 * also how a refused offer is recovered: the line is offered inactive. */
#define SHARE_CONFIRM_MS 15000
#define SHARE_STOP_MS 10000
static void share_end(voice_client *v, const char *notice)
{
    if (v->share_state != VOICE_SHARE_STARTING && v->share_state != VOICE_SHARE_LIVE)
        return;
    snprintf(v->share_notice, sizeof(v->share_notice), "%s", notice ? notice : "");
    v->share_state = VOICE_SHARE_STOPPING;
    v->share_announced = v->share_offered = false;
    ++v->revision;
}
static bool share_refused(voice_client *v, const char *code)
{
    if (v->share_state == VOICE_SHARE_IDLE || !v->share_announced ||
        (strcmp(code, "voice-invalid-sdp") && strcmp(code, "voice-codec-unsupported") &&
         strcmp(code, "voice-forbidden") && strcmp(code, "voice-rate-limited") &&
         strcmp(code, "voice-not-found")))
        return false;
    voice_audio_diagnostic("screen share refused: %s", code);
    /* A refused offer gets no answer. */
    v->offer_pending = false;
    if (v->share_state == VOICE_SHARE_STOPPING) {
        /* The stop itself was refused: nothing more to undo. */
        v->share_state = VOICE_SHARE_IDLE;
        v->share_announced = v->share_started = v->share_capturing = v->share_offered = false;
        ++v->revision;
        return true;
    }
    share_end(v, !strcmp(code, "voice-codec-unsupported")
                     ? _("O servidor não aceita o formato de vídeo desta tela.")
                 : !strcmp(code, "voice-forbidden")
                     ? _("Você não tem permissão para compartilhar a tela nesta chamada.")
                     : _("O servidor recusou o compartilhamento da tela."));
    return true;
}
static void share_poll(voice_client *v, uint64_t now)
{
    if (active != v || v->state != VOICE_CONNECTED || v->share_state == VOICE_SHARE_IDLE)
        return;
    int own = voice_screen_sharing(v, v->channel, auth_user_id(v->auth));
    if (v->share_state == VOICE_SHARE_STARTING) {
        if (!v->share_announced) {
            if (v->offer_pending) {
                /* An earlier offer never got its answer: the share cannot go. */
                if (now >= v->share_until)
                    share_end(v, _("O servidor não confirmou o compartilhamento da tela."));
                return;
            }
            v->share_announced = true;
            v->share_offered = false;
            v->share_until = now + SHARE_CONFIRM_MS;
            if (!send_event(v, json_pack("{s:s}", "type", "screen_share_start"))) {
                share_end(v, _("Fila de sinalização de voz cheia."));
                return;
            }
            v->share_started = true;
            if (!fake_media()) {
                if (!voice_audio_share_start(v->audio, &v->share_request, v->video_codec)) {
                    share_end(v, _("Não foi possível iniciar a captura da tela."));
                    return;
                }
                v->share_capturing = true;
            }
        } else if (own == 1) {
            v->share_state = VOICE_SHARE_LIVE;
            ++v->revision;
        } else if (now >= v->share_until)
            share_end(v, _("O servidor não confirmou o compartilhamento da tela."));
    } else if (v->share_state == VOICE_SHARE_LIVE) {
        if (own == 0)
            share_end(v, _("O servidor encerrou o compartilhamento da tela."));
    } else if (!v->share_announced) {
        /* Nothing was announced or captured: nothing to undo. */
        if (v->offer_pending && (v->share_started || v->share_capturing))
            return;
        v->share_announced = true;
        v->share_offered = false;
        v->share_until = now + SHARE_STOP_MS;
        if (v->share_started)
            send_event(v, json_pack("{s:s}", "type", "screen_share_stop"));
        if (v->share_capturing)
            voice_audio_share_stop(v->audio);
    } else if (!v->share_capturing || (v->share_offered && !v->offer_pending) ||
               now >= v->share_until) {
        /* The line is inactive again, or was never offered. */
        v->share_state = VOICE_SHARE_IDLE;
        v->share_announced = v->share_started = v->share_capturing = v->share_offered = false;
        ++v->revision;
    }
}
static bool watch_error(voice_client *v, const char *code)
{
    uint64_t now = 0;
    net_now_ms(&now);
    bool listening = v->listen_op != WATCH_NONE || now < v->listen_refused;
    if ((v->watch_op == WATCH_NONE && !listening) ||
        (strcmp(code, "voice-not-found") && strcmp(code, "voice-room-full") &&
         strcmp(code, "voice-rate-limited")))
        return false;
    if (v->watch_op == WATCH_NONE) {
        /* Errors name no request: only one operation is ever pending. A
         * refused subscription holds nothing, so it is asked for again. */
        voice_audio_diagnostic("screen audio refused: %s", code);
        if (*v->listen_server) {
            v->listen_server[0] = 0;
            v->listen_next = now + watch_backoff(v->listen_attempts++);
        }
        v->listen_op = WATCH_NONE;
        v->listen_refused = 0;
        return true;
    }
    voice_audio_diagnostic("screen watch refused: %s", code);
    if (v->watch_op == WATCH_UNSUBSCRIBING) {
        v->watch_op = WATCH_NONE;
        return true;
    }
    /* Nothing was subscribed; a full server still holds an old slot. */
    json_t *current = json_string(v->watch_server);
    for (size_t i = json_array_size(v->watched); i > 0; --i)
        if (json_equal(json_array_get(v->watched, i - 1), current))
            json_array_remove(v->watched, i - 1);
    json_decref(current);
    watch_failed(v, now);
    if (!strcmp(code, "voice-room-full"))
        watch_resync(v);
    return true;
}
static bool listen_send(voice_client *v, const char *type, const char *publisher)
{
    return send_event(v, json_pack("{s:s,s:s,s:s}", "type", type, "publisher_id", publisher, "kind",
                                   "screen_audio"));
}
/* A watched screen's audio is subscribed after its picture arrives, on
 * servers that report screen audio and only while its sharer sends it. Like
 * pictures, one operation at a time, settled before the next. */
static void listen_poll(voice_client *v, uint64_t now)
{
    if (active != v || v->state != VOICE_CONNECTED)
        return;
    if (v->listen_op != WATCH_NONE) {
        if (now < v->listen_until)
            return;
        if (v->listen_op == WATCH_SUBSCRIBING)
            v->listen_attempts = 0;
        v->listen_op = WATCH_NONE;
    }
    bool wanted = *v->listen_target && v->screen_audio_reported &&
                  voice_screen_audio(v, v->channel, v->listen_target) == 1 &&
                  voice_screen_sharing(v, v->channel, v->listen_target) == 1;
    if (v->watch_op != WATCH_NONE)
        return;
    if (*v->listen_server && (!wanted || strcmp(v->listen_server, v->listen_target))) {
        listen_send(v, "track_unsubscribe", v->listen_server);
        v->listen_server[0] = 0;
        v->listen_op = WATCH_UNSUBSCRIBING;
        v->listen_until = now + WATCH_SETTLE_MS;
        v->listen_refused = now + WATCH_FRAME_MS;
        return;
    }
    if (!wanted || *v->listen_server || now < v->listen_next ||
        strcmp(v->watch_server, v->listen_target) || v->watch_state != VOICE_WATCH_LIVE)
        return;
    if (!listen_send(v, "track_subscribe", v->listen_target)) {
        v->listen_next = now + watch_backoff(v->listen_attempts++);
        return;
    }
    snprintf(v->listen_server, sizeof(v->listen_server), "%s", v->listen_target);
    v->listen_op = WATCH_SUBSCRIBING;
    v->listen_until = now + WATCH_SETTLE_MS;
    v->listen_refused = now + WATCH_FRAME_MS;
}
/* With routes known, the watched slot is the one whose route carries the
 * watched screen, and the worker lets through that route alone: whatever the
 * other slots still carry, and what came before the route on this one, never
 * reaches the frames. The worker is told only of a change. */
static void routes_apply(voice_client *v)
{
    if (!v->routes_known)
        return;
    uint32_t pass[VOICE_VIDEO_SLOTS] = {0};
    int slot = -1;
    for (unsigned i = 0; i < VOICE_VIDEO_SLOTS; ++i)
        if (*v->watch_server && v->route_id[i] && !strcmp(v->route_user[i], v->watch_server)) {
            pass[i] = v->route_id[i];
            if (slot < 0)
                slot = (int)i;
        }
    if (slot != v->watch_slot) {
        v->watch_slot = slot;
        ++v->revision;
    }
    if (v->routes_told && !memcmp(pass, v->routes_sent, sizeof(pass)))
        return;
    if (fake_media() || voice_audio_routes(v->audio, pass)) {
        memcpy(v->routes_sent, pass, sizeof(pass));
        v->routes_told = true;
    }
}
/* papo-backend#57: which publisher's camera or screen each video slot carries
 * and the route its packets are stamped with. A snapshot replaces the
 * previous one, and one older than the last applied came late. Only screens
 * are watched: a camera's slot carries nothing to show. */
static bool video_routes(voice_client *v, const json_t *event)
{
    const json_t *revision = json_object_get(event, "revision"),
                 *routes = json_object_get(event, "routes");
    if (!json_is_integer(revision) || json_integer_value(revision) < 1 || !json_is_array(routes) ||
        json_array_size(routes) > 64)
        return false;
    uint64_t number = (uint64_t)json_integer_value(revision);
    if (v->routes_known && number < v->routes_revision)
        return true;
    char users[VOICE_VIDEO_SLOTS][37] = {{0}};
    uint32_t ids[VOICE_VIDEO_SLOTS] = {0};
    size_t i;
    json_t *route;
    json_array_foreach(routes, i, route)
    {
        const json_t *id = json_object_get(route, "rtp_route_id");
        const char *track = str(route, "track_id"), *kind = str(route, "kind"),
                   *user = str(route, "user_id");
        unsigned slot;
        char extra;
        if (!json_is_integer(id) || json_integer_value(id) < 1 ||
            json_integer_value(id) > (json_int_t)UINT32_MAX || !uuid(user) ||
            (strcmp(kind, "video") && strcmp(kind, "screen")) ||
            sscanf(track, "papo-video-%u%c", &slot, &extra) != 1)
            return false;
        /* A slot this call has no line for brings nothing here. */
        if (slot < VOICE_VIDEO_SLOTS && !strcmp(kind, "screen")) {
            ids[slot] = (uint32_t)json_integer_value(id);
            snprintf(users[slot], sizeof(users[slot]), "%s", user);
        }
    }
    memcpy(v->route_user, users, sizeof(users));
    memcpy(v->route_id, ids, sizeof(ids));
    v->routes_known = true;
    v->routes_revision = number;
    voice_audio_diagnostic("video routes revision %llu: %zu", (unsigned long long)number,
                           json_array_size(routes));
    routes_apply(v);
    return true;
}
static void watch_poll(voice_client *v, uint64_t now)
{
    if (active != v || v->state != VOICE_CONNECTED)
        return;
    /* A screen whose sharing stopped is no longer watched. */
    if (*v->watch_target && voice_screen_sharing(v, v->channel, v->watch_target) == 0) {
        v->watch_target[0] = 0;
        v->watch_state = VOICE_WATCH_IDLE;
        ++v->revision;
    }
    routes_apply(v);
    fake_frame(v, now);
    bool frame = false;
    for (unsigned slot = 0; slot < VOICE_VIDEO_SLOTS; ++slot) {
        uint64_t seen = frame_revision(v, slot);
        if (seen == v->watch_seen[slot])
            continue;
        v->watch_seen[slot] = seen;
        if (!*v->watch_server || v->watch_op == WATCH_UNSUBSCRIBING)
            continue;
        if (v->routes_known) {
            /* The routes name the slot; the others let nothing through. */
            frame |= (int)slot == v->watch_slot;
            continue;
        }
        if (v->watch_slot < 0)
            v->watch_slot = (int)slot;
        if ((int)slot == v->watch_slot)
            frame = true;
        else
            watch_resync(v);
    }
    if (v->watch_op == WATCH_SUBSCRIBING && frame) {
        v->watch_op = WATCH_NONE;
        v->watch_attempts = 0;
        v->watch_state = VOICE_WATCH_LIVE;
        ++v->revision;
    } else if (v->watch_op == WATCH_SUBSCRIBING && now >= v->watch_until) {
        /* No frame came: release the slot before trying again. */
        watch_send(v, "track_unsubscribe", v->watch_server);
        watch_failed(v, now);
        v->watch_op = WATCH_UNSUBSCRIBING;
        v->watch_until = now + WATCH_SETTLE_MS;
    } else if (v->watch_op == WATCH_UNSUBSCRIBING && now >= v->watch_until)
        v->watch_op = WATCH_NONE;
    if (v->watch_op != WATCH_NONE || v->listen_op != WATCH_NONE || now < v->watch_next)
        return;
    if (*v->watch_server && strcmp(v->watch_server, v->watch_target)) {
        watch_send(v, "track_unsubscribe", v->watch_server);
        v->watch_server[0] = 0;
        v->watch_slot = -1;
        v->watch_op = WATCH_UNSUBSCRIBING;
        v->watch_until = now + WATCH_SETTLE_MS;
        return;
    }
    if (*v->watch_server || !*v->watch_target || v->watch_state == VOICE_WATCH_FAILED ||
        !voice_screens_viewable(v) || voice_screen_sharing(v, v->channel, v->watch_target) != 1)
        return;
    /* Everything the slots still carry from another publisher is cut at this
     * boundary; a slot that already carries this one goes on from where it was. */
    if (!voice_audio_watch(v->audio, ++v->watch_generation, v->watch_target) ||
        !watch_send(v, "track_subscribe", v->watch_target)) {
        watch_failed(v, now);
        return;
    }
    for (unsigned slot = 0; slot < VOICE_VIDEO_SLOTS; ++slot)
        v->watch_seen[slot] = frame_revision(v, slot);
    fake_drop(v);
    v->fake_due = now + 150;
    snprintf(v->watch_server, sizeof(v->watch_server), "%s", v->watch_target);
    json_t *publisher = json_string(v->watch_server);
    bool known = false;
    for (size_t i = 0; i < json_array_size(v->watched); ++i)
        known |= json_equal(json_array_get(v->watched, i), publisher);
    if (!known) {
        if (json_array_size(v->watched) >= WATCHED_LIMIT)
            json_array_remove(v->watched, 0);
        json_array_append(v->watched, publisher);
    }
    json_decref(publisher);
    v->watch_slot = -1;
    routes_apply(v); /* What the slots let through goes with the new generation. */
    v->watch_op = WATCH_SUBSCRIBING;
    v->watch_until = now + WATCH_FRAME_MS;
    v->watch_state = VOICE_WATCH_WAITING;
    ++v->revision;
}
static bool speakers(voice_client *v, const char *channel, const json_t *ids)
{
    if (!uuid(channel) || !json_is_array(ids) || json_array_size(ids) > 4096)
        return false;
    size_t i;
    json_t *id;
    json_array_foreach(ids, i, id) if (!uuid(json_string_value(id))) return false;
    return json_object_set(v->speakers, channel, (json_t *)ids) == 0;
}
/* papo-backend#57: an event meant for one entry into a call names it. One
 * that names another, such as an earlier call on this connection, is not for
 * this one; instances that name none keep the behaviour from before. */
static bool other_peer(const voice_client *v, const json_t *event)
{
    const json_t *id = json_object_get(event, "peer_id");
    return id && (!*v->peer || !json_is_string(id) || strcmp(json_string_value(id), v->peer));
}
/* Whether the user's voice_leave in this call's channel ends this entry. */
static bool own_leave(const voice_client *v, const json_t *event)
{
    if (v->state == VOICE_IDLE || v->state == VOICE_ICE)
        return false; /* Nothing was joined yet. */
    if (!json_object_get(event, "peer_id") || *v->peer)
        return !other_peer(v, event);
    /* Left before voice_joined named the entry: this is the confirmation. */
    return v->state == VOICE_LEAVING;
}
bool voice_event(voice_client *v, const json_t *event)
{
    const char *type = str(event, "type"), *channel = str(event, "channel_id"),
               *user = str(event, "user_id");
    if (!v)
        return false;
    if (!strncmp(type, "voice_", 6) || !strcmp(type, "active_speaker_update")) {
        const json_t *muted = json_object_get(event, "muted");
        voice_audio_diagnostic("ws in %s user=%s self=%d muted=%s", type, user,
                               *user && !strcmp(user, auth_user_id(v->auth)),
                               json_is_boolean(muted) ? (json_is_true(muted) ? "true" : "false")
                                                      : "-");
    }
    if (!strcmp(type, "presence_sync")) {
        const json_t *members = json_object_get(event, "members");
        if (!json_is_array(members) || json_array_size(members) > 10000)
            return false;
        json_t *old = v->rooms;
        v->rooms = json_object();
        if (!v->rooms) {
            v->rooms = old;
            return false;
        }
        size_t i, j;
        json_t *m, *id;
        bool ok = true;
        json_array_foreach(members, i, m)
        {
            json_t *channels = json_object_get(m, "user_voice");
            if (!channels)
                continue; /* Old instance: no authoritative directory before join. */
            if (!json_is_array(channels) || json_array_size(channels) > 64) {
                ok = false;
                break;
            }
            json_array_foreach(channels, j, id) if (!member(v, json_string_value(id),
                                                            str(m, "user_id"), true)) ok = false;
        }
        if (!ok) {
            json_decref(v->rooms);
            v->rooms = old;
            return false;
        }
        json_decref(old);
        json_object_clear(v->speakers);
        prune_states(v, &v->mutes);
        prune_states(v, &v->shares);
        ++v->revision;
        return true;
    }
    if (!strcmp(type, "voice_state_update")) {
        const json_t *value = json_object_get(event, "muted");
        if (!json_is_boolean(value) || !member(v, channel, user, true) ||
            !set_mute(v, channel, user, json_is_true(value)) || !set_share(v, channel, user, event))
            return false;
        if (json_is_true(value))
            remove_id(json_object_get(v->speakers, channel), user);
        if (!strcmp(channel, v->channel) && !strcmp(user, auth_user_id(v->auth)))
            v->server_muted = json_is_true(value);
    } else if (!strcmp(type, "voice_leave")) {
        bool own = !strcmp(channel, v->channel) && !strcmp(user, auth_user_id(v->auth)),
             ends = own && own_leave(v, event);
        /* Another entry of this user left, an earlier one or another
         * device's: this one stays in the call and among its members. */
        if (own && !ends && v->state > VOICE_ICE && v->state < VOICE_FAILED)
            return true;
        if (!member(v, channel, user, false))
            return false;
        if (ends)
            idle(v);
    } else if (!strcmp(type, "active_speaker_update")) {
        if (!speakers(v, channel, json_object_get(event, "user_ids")))
            return false;
    } else if (!strcmp(type, "voice_joined")) {
        if (v->state != VOICE_JOINING || strcmp(channel, v->channel))
            return true;
        const json_t *members = json_object_get(event, "members"),
                     *peer = json_object_get(event, "peer_id");
        const char *name = json_string_value(peer);
        if ((peer && (!name || !*name || strlen(name) >= sizeof(v->peer))) ||
            !json_is_array(members) || json_array_size(members) > 4096 ||
            json_object_set_new(v->rooms, channel, json_array()) < 0)
            return false;
        size_t i;
        json_t *m;
        json_object_del(v->mutes, channel);
        json_object_del(v->shares, channel);
        json_array_foreach(members, i, m)
        {
            const json_t *muted = json_object_get(m, "muted");
            if (!member(v, channel, str(m, "user_id"), true))
                return false;
            if (json_is_boolean(muted) &&
                !set_mute(v, channel, str(m, "user_id"), json_is_true(muted)))
                return false;
            if (!set_share(v, channel, str(m, "user_id"), m))
                return false;
        }
        if (!speakers(v, channel, json_object_get(event, "active_speakers")))
            return false;
        snprintf(v->peer, sizeof(v->peer), "%s", name ? name : "");
        v->server_muted = v->requested_muted = true;
        if (fake_media()) {
            v->engine = true;
            v->state = VOICE_CONNECTED;
            v->deadline = 0;
            v->decode_vp8 = v->decode_vp9 = v->decode_h264 = true;
            v->encode_vp8 = v->encode_vp9 = v->encode_h264 = true;
            snprintf(v->video_codec, sizeof(v->video_codec), "VP8");
            v->video_slots = VOICE_VIDEO_SLOTS;
            ++v->revision;
            return true;
        }
        voice_offer_layout layout = {.microphones =
                                         audio_config_slots(&settings, auth_instance_url(v->auth)),
                                     .screen_audio = VOICE_SCREEN_AUDIO_SLOTS,
                                     .video = VOICE_VIDEO_SLOTS};
        v->engine = voice_audio_start(v->audio, v->epoch, &settings, &layout, v->ice, false);
        if (!v->engine) {
            fail(v, _("Não foi possível iniciar o áudio."));
            return true;
        }
        voice_audio_output(v->audio, output);
        voice_audio_screen_mute(v->audio, !screen_output);
        v->state = VOICE_NEGOTIATING;
    } else if (!strcmp(type, "voice_offer") || !strcmp(type, "voice_answer")) {
        if (strcmp(channel, v->channel) || !v->engine || v->state == VOICE_LEAVING ||
            other_peer(v, event))
            return true;
        if (!voice_audio_description(v->audio, !strcmp(type, "voice_offer") ? "offer" : "answer",
                                     str(event, "sdp")))
            return false;
        v->remote_description = true;
        if (!strcmp(type, "voice_answer"))
            v->offer_pending = false;
        for (size_t i = 0; i < json_array_size(v->early_remote); ++i) {
            json_t *candidate = json_array_get(v->early_remote, i);
            if (!voice_audio_candidate(
                    v->audio,
                    (unsigned)json_integer_value(json_object_get(candidate, "sdp_mline_index")),
                    str(candidate, "candidate")))
                return false;
        }
        json_array_clear(v->early_remote);
    } else if (!strcmp(type, "voice_ice_candidate")) {
        if (strcmp(channel, v->channel) || !v->engine || other_peer(v, event))
            return true;
        json_t *index = json_object_get(event, "sdp_mline_index");
        json_int_t line = json_integer_value(index);
        if ((index && !json_is_null(index) && !json_is_integer(index)) || line < 0 || line > 128 ||
            !*str(event, "candidate") || strlen(str(event, "candidate")) > 4096)
            return false;
        if (!v->remote_description) {
            if (json_array_size(v->early_remote) >= 128 ||
                json_array_append(v->early_remote, (json_t *)event) < 0)
                return false;
        } else if (!voice_audio_candidate(v->audio, (unsigned)line, str(event, "candidate")))
            return false;
    } else if (!strcmp(type, "error") && g_str_has_prefix(str(event, "code"), "voice-")) {
        voice_audio_diagnostic("ws error code=%s message=%s", str(event, "code"),
                               str(event, "message"));
        if (active != v)
            return true;
        /* Asynchronous errors name their call (papo-backend#57): another
         * channel's or an earlier entry's is not this call's. */
        if ((json_object_get(event, "channel_id") && strcmp(channel, v->channel)) ||
            other_peer(v, event))
            return true;
        if (*channel && !strcmp(str(event, "code"), "voice-room-closed")) {
            /* The channel was deleted: the server has already ended the call. */
            idle(v);
            snprintf(v->notice, sizeof(v->notice),
                     _("Chamada encerrada: o canal de voz foi excluído."));
        } else if (v->state == VOICE_LEAVING && !strcmp(str(event, "code"), "voice-not-found"))
            idle(v);
        else if (watch_error(v, str(event, "code")) || share_refused(v, str(event, "code")))
            return true;
        else
            fail(v, !strcmp(str(event, "code"), "voice-invalid-sdp")
                        ? _("Negociação recusada. Confira os fluxos de áudio desta instância.")
                        : _("O servidor recusou a operação de voz. Confira permissões e "
                            "disponibilidade."));
    } else if (!strcmp(type, "voice_audio_routes"))
        return true; /* Slot IDs are not stable identities; UI uses the server's speaker IDs. */
    else if (!strcmp(type, "voice_video_routes")) {
        if (strcmp(channel, v->channel) || !v->engine || other_peer(v, event))
            return true;
        if (!video_routes(v, event))
            return false;
    } else
        return !strncmp(type, "voice_", 6);
    ++v->revision;
    return true;
}
static bool want_transmit(void)
{
    return microphone && !tester && (!settings.push_to_talk || pressed);
}
/* Servers rank only the loudest publishers, and the contract does not require
 * the local publisher to appear in active_speaker_update. Use the same local
 * level that feeds the microphone meter so your own name also turns green. */
#define SELF_SPEAKING_RMS (-50.0)
#define SELF_SPEAKING_HOLD_MS 400
static void update_speaking(voice_client *v, uint64_t now, bool audible)
{
    bool transmitting = v->state == VOICE_CONNECTED && want_transmit();
    if (audible && transmitting)
        v->speaking_until = now + SELF_SPEAKING_HOLD_MS;
    bool speaking = transmitting && now < v->speaking_until;
    if (speaking != v->speaking) {
        v->speaking = speaking;
        ++v->revision;
    }
}
static bool dispatch(voice_client *v, uint64_t now)
{
    if (!v->token_time)
        v->token_time = now;
    v->tokens = MIN(20.0, v->tokens + (now - v->token_time) / 100.0);
    v->token_time = now;
    bool changed = false;
    while (v->tokens >= 1 && json_array_size(v->outgoing) && auth_ws_state(v->auth) == WS_OPEN) {
        if (!auth_send_event(v->auth, json_array_get(v->outgoing, 0)))
            break; /* Existing bounded WS queue will drain in the event loop. */
        json_array_remove(v->outgoing, 0);
        v->tokens -= 1;
        changed = true;
    }
    return changed;
}
bool voice_poll(voice_client *v)
{
    if (!v)
        return false;
    uint64_t before = v->revision, now = 0;
    net_now_ms(&now);
    /* A stalled event loop delays WebSocket heartbeats and can end the call. */
    if (v->polled_at && now - v->polled_at > 1000 && v->state != VOICE_IDLE)
        voice_audio_diagnostic("event loop gap %llu ms, ws state=%d",
                               (unsigned long long)(now - v->polled_at),
                               (int)auth_ws_state(v->auth));
    v->polled_at = now;
    if (v->context != auth_context_generation(v->auth) || v->ws_epoch != auth_ws_epoch(v->auth) ||
        (!auth_has_session(v->auth) &&
         (v->state != VOICE_IDLE || v->engine || json_object_size(v->rooms))) ||
        (v->state > VOICE_ICE && v->state < VOICE_FAILED && auth_ws_state(v->auth) != WS_OPEN)) {
        bool in_call = v->state != VOICE_IDLE && v->state != VOICE_FAILED;
        if (in_call)
            voice_audio_diagnostic(
                "call ended by session/realtime change: context %s, ws epoch %llu -> %llu, "
                "session=%d, ws state=%d (%s), call state=%d",
                v->context != auth_context_generation(v->auth) ? "changed" : "same",
                (unsigned long long)v->ws_epoch, (unsigned long long)auth_ws_epoch(v->auth),
                auth_has_session(v->auth), (int)auth_ws_state(v->auth), auth_ws_message(v->auth),
                (int)v->state);
        idle(v);
        json_object_clear(v->rooms);
        json_object_clear(v->speakers);
        json_object_clear(v->mutes);
        json_object_clear(v->shares);
        v->screen_audio_reported = false;
        v->context = auth_context_generation(v->auth);
        v->ws_epoch = auth_ws_epoch(v->auth);
        if (in_call)
            snprintf(v->notice, sizeof(v->notice),
                     _("Chamada encerrada: conexão ou sessão interrompida."));
    }
    if (!active && *v->pending) {
        permission_decision decision =
            permissions_channel(auth_permissions(v->auth), v->pending, PERMISSION_CONNECT_VOICE);
        if (!auth_has_session(v->auth)) {
            v->pending[0] = 0;
            v->pending_until = 0;
            v->notice[0] = 0;
            ++v->revision;
        } else if (decision == PERMISSION_DENIED) {
            v->pending[0] = 0;
            v->pending_until = 0;
            snprintf(v->notice, sizeof(v->notice),
                     _("Voz indisponível ou sem permissão de conexão."));
            ++v->revision;
        } else if (decision == PERMISSION_ALLOWED && auth_ws_state(v->auth) == WS_OPEN) {
            char channel[37];
            snprintf(channel, sizeof(channel), "%s", v->pending);
            v->pending[0] = 0;
            v->pending_until = 0;
            begin(v, channel);
        } else if (now >= v->pending_until) {
            v->pending[0] = 0;
            v->pending_until = 0;
            snprintf(v->notice, sizeof(v->notice),
                     _("Não foi possível entrar na chamada de voz. Tente novamente."));
            ++v->revision;
        }
    }
    json_t *event;
    while ((event = voice_audio_pop(v->audio))) {
        const char *type = str(event, "type");
        if (!strcmp(type, "devices")) {
            json_t *devices = json_object_get(event, "devices");
            if (json_is_array(devices)) {
                json_decref(v->devices);
                v->devices = json_incref(devices);
                ++v->revision;
            }
        } else if (!strcmp(type, "share_support")) {
            v->encode_vp8 = json_is_true(json_object_get(event, "vp8"));
            v->encode_vp9 = json_is_true(json_object_get(event, "vp9"));
            v->encode_h264 = json_is_true(json_object_get(event, "h264"));
            v->capture_x11 = json_is_true(json_object_get(event, "x11"));
            v->capture_test = json_is_true(json_object_get(event, "test"));
            v->capture_portal = json_is_true(json_object_get(event, "portal"));
            v->capture_windows = json_is_true(json_object_get(event, "windows"));
            v->capture_macos = json_is_true(json_object_get(event, "macos"));
            ++v->revision;
        } else if (!strcmp(type, "share_audio")) {
            /* Read when the share dialog opens: nothing on screen changes with it. */
            v->capture_audio = json_is_true(json_object_get(event, "available"));
        } else if (!strcmp(type, "video_support")) {
            v->decode_vp8 = json_is_true(json_object_get(event, "vp8"));
            v->decode_vp9 = json_is_true(json_object_get(event, "vp9"));
            v->decode_h264 = json_is_true(json_object_get(event, "h264"));
            ++v->revision;
        } else if ((uint64_t)json_integer_value(json_object_get(event, "epoch")) == v->epoch &&
                   v->engine) {
            if (!strcmp(type, "audio_error"))
                fail(v, _("Falha no áudio. Confira dispositivos, permissões e plugins GStreamer."));
            else if (!strcmp(type, "share_error")) {
                if (v->share_state == VOICE_SHARE_STARTING || v->share_state == VOICE_SHARE_LIVE)
                    share_end(v, _("A captura da tela parou. O compartilhamento foi encerrado."));
            } else if (!strcmp(type, "layout")) {
                snprintf(v->video_codec, sizeof(v->video_codec), "%s", str(event, "video_codec"));
                json_int_t slots = json_integer_value(json_object_get(event, "video_slots"));
                v->video_slots = slots > 0 ? (unsigned)MIN(slots, VOICE_VIDEO_SLOTS) : 0;
                ++v->revision;
            } else if (!strcmp(type, "video_error") || !strcmp(type, "video_unsupported")) {
                /* A screen's decoder broke: that screen is retried, the call stays. */
                if (*v->watch_server &&
                    json_integer_value(json_object_get(event, "slot")) == v->watch_slot) {
                    watch_send(v, "track_unsubscribe", v->watch_server);
                    watch_failed(v, now);
                    v->watch_op = WATCH_UNSUBSCRIBING;
                    v->watch_until = now + WATCH_SETTLE_MS;
                }
            } else if (!strcmp(type, "level")) {
                v->rms = json_number_value(json_object_get(event, "rms"));
                v->peak = json_number_value(json_object_get(event, "peak"));
                update_speaking(v, now, v->rms > SELF_SPEAKING_RMS);
                if (tester == v)
                    ++v->revision;
            } else if (!strcmp(type, "connection")) {
                int state = (int)json_integer_value(json_object_get(event, "state"));
                if (state == 2) { /* GST_WEBRTC_PEER_CONNECTION_STATE_CONNECTED. */
                    v->state = VOICE_CONNECTED;
                    v->deadline = 0;
                    ++v->revision;
                } else if (state == 3) {
                    voice_audio_transmit(v->audio, false);
                    v->state = VOICE_NEGOTIATING;
                    v->deadline = now + 10000;
                    ++v->revision;
                } else if (state == 4 || state == 5)
                    fail(v, _("Conexão de voz interrompida. Entre novamente para tentar."));
            } else if (!strcmp(type, "offer") || !strcmp(type, "answer")) {
                if (!send_event(v,
                                json_pack("{s:s,s:s}", "type",
                                          !strcmp(type, "offer") ? "voice_offer" : "voice_answer",
                                          "sdp", str(event, "sdp"))))
                    fail(v, _("Fila de sinalização de voz cheia."));
                else {
                    v->local_description = true;
                    if (!strcmp(type, "offer")) {
                        v->offer_pending = true;
                        if (v->share_announced)
                            v->share_offered = true;
                    }
                    for (size_t i = 0; i < json_array_size(v->early_local); ++i)
                        send_event(v, json_incref(json_array_get(v->early_local, i)));
                    json_array_clear(v->early_local);
                }
            } else if (!strcmp(type, "candidate")) {
                json_t *candidate =
                    json_pack("{s:s,s:s,s:i}", "type", "voice_ice_candidate", "candidate",
                              str(event, "candidate"), "sdp_mline_index",
                              (int)json_integer_value(json_object_get(event, "line")));
                bool ok;
                if (v->local_description)
                    ok = send_event(v, candidate);
                else {
                    ok = candidate && json_array_size(v->early_local) < 128 &&
                         json_array_append(v->early_local, candidate) == 0;
                    json_decref(candidate);
                }
                if (!ok)
                    fail(v, _("Fila de candidatos ICE cheia."));
            }
        }
        json_decref(event);
    }
    /* Clear the hold when levels stop arriving or transmission is disabled. */
    update_speaking(v, now, false);
    if (v->state == VOICE_CONNECTED) {
        if (permissions_channel(auth_permissions(v->auth), v->channel, PERMISSION_CONNECT_VOICE) ==
            PERMISSION_DENIED) {
            voice_leave(v);
            snprintf(v->notice, sizeof(v->notice),
                     _("Chamada encerrada: permissão de voz removida."));
        }
    }
    if (v->state == VOICE_CONNECTED) {
        bool muted = !want_transmit();
        if (muted != v->requested_muted) {
            /* Coalesce pending mute changes, never repeat key autorepeat events. */
            for (size_t i = json_array_size(v->outgoing); i > 0; --i)
                if (!strcmp(str(json_array_get(v->outgoing, i - 1), "type"), "voice_mute"))
                    json_array_remove(v->outgoing, i - 1);
            if (send_event(v, json_pack("{s:s,s:b}", "type", "voice_mute", "muted", muted)))
                v->requested_muted = muted;
        }
        voice_audio_transmit(v->audio, !muted && !v->server_muted);
    }
    if (v->deadline && now >= v->deadline)
        fail(v, _("Tempo de conexão/saída esgotado. Entre novamente para tentar."));
    watch_poll(v, now);
    listen_poll(v, now);
    share_poll(v, now);
    dispatch(v, now);
    if (!active && next_call) {
        voice_client *next = next_call;
        char channel[37];
        snprintf(channel, sizeof(channel), "%s", next->next_channel);
        next_call = NULL;
        begin(next, channel);
    }
    return before != v->revision;
}
voice_state voice_get_state(const voice_client *v)
{
    return v ? v->state : VOICE_IDLE;
}
const char *voice_channel(const voice_client *v)
{
    return v ? v->channel : "";
}
const char *voice_notice(const voice_client *v)
{
    return v ? v->notice : "";
}
uint64_t voice_revision(const voice_client *v)
{
    return v ? v->revision : 0;
}
const json_t *voice_members(const voice_client *v, const char *channel)
{
    return v ? json_object_get(v->rooms, channel) : NULL;
}
bool voice_speaking(const voice_client *v, const char *channel, const char *user)
{
    if (!v)
        return false;
    if (v->speaking && !strcmp(channel, v->channel) && !strcmp(user, auth_user_id(v->auth)))
        return true;
    return includes(json_object_get(v->speakers, channel), user);
}
int voice_muted(const voice_client *v, const char *channel, const char *user)
{
    if (!v || !uuid(channel) || !uuid(user))
        return -1;
    const json_t *users = json_object_get(v->mutes, channel);
    const json_t *muted = users ? json_object_get(users, user) : NULL;
    return json_is_boolean(muted) ? (json_is_true(muted) ? 1 : 0) : -1;
}
static json_int_t share_bits(const voice_client *v, const char *channel, const char *user)
{
    if (!v || !uuid(channel) || !uuid(user))
        return -1;
    const json_t *users = json_object_get(v->shares, channel);
    const json_t *bits = users ? json_object_get(users, user) : NULL;
    return json_is_integer(bits) ? json_integer_value(bits) : -1;
}
int voice_screen_sharing(const voice_client *v, const char *channel, const char *user)
{
    json_int_t bits = share_bits(v, channel, user);
    return bits < 0 ? -1 : (bits & SHARE_SCREEN) != 0;
}
int voice_screen_audio(const voice_client *v, const char *channel, const char *user)
{
    json_int_t bits = share_bits(v, channel, user);
    return bits < 0 || !v->screen_audio_reported ? -1 : (bits & SHARE_AUDIO) != 0;
}
bool voice_screen_audio_supported(const voice_client *v)
{
    return v && v->screen_audio_reported;
}
/* Whether this installation handles the codec the server answered with. */
static bool codec_ready(const voice_client *v, bool encode)
{
    return !strcmp(v->video_codec, "VP8")    ? (encode ? v->encode_vp8 : v->decode_vp8)
           : !strcmp(v->video_codec, "VP9")  ? (encode ? v->encode_vp9 : v->decode_vp9)
           : !strcmp(v->video_codec, "H264") ? (encode ? v->encode_h264 : v->decode_h264)
                                             : false;
}
bool voice_screens_viewable(const voice_client *v)
{
    return v && v == active && v->state == VOICE_CONNECTED && v->video_slots &&
           codec_ready(v, false);
}
const char *voice_video_codec(const voice_client *v)
{
    return v ? v->video_codec : "";
}
bool voice_watch(voice_client *v, const char *publisher, bool live)
{
    if (!v || v != active || !uuid(publisher))
        return false;
    if (strcmp(v->watch_target, publisher) || v->watch_state == VOICE_WATCH_FAILED) {
        snprintf(v->watch_target, sizeof(v->watch_target), "%s", publisher);
        v->watch_attempts = 0;
        v->watch_next = 0;
        v->watch_state = VOICE_WATCH_WAITING;
        if (strcmp(v->watch_server, publisher))
            v->watch_slot = -1;
        ++v->revision;
    }
    v->watch_live = live;
    return true;
}
void voice_watch_stop(voice_client *v)
{
    if (!v || !*v->watch_target)
        return;
    v->watch_target[0] = 0;
    v->watch_state = VOICE_WATCH_IDLE;
    ++v->revision;
}
const char *voice_share_blocked(const voice_client *v)
{
    if (!v || v != active || v->state != VOICE_CONNECTED)
        return _("Entre na chamada para compartilhar a tela.");
    if (!codec_ready(v, true))
        return _("Esta instalação não tem o codificador de vídeo para compartilhar a tela.");
    return NULL;
}
bool voice_share_audio(const voice_client *v)
{
    /* Tests of a system that cannot share the computer's sound. */
    if (fake_media())
        return v && !g_getenv("PAPO_VOICE_FAKE_MEDIA_NO_AUDIO");
    return v && v->capture_audio;
}
bool voice_share_captures(const voice_client *v, voice_share_kind kind)
{
    if (!v)
        return false;
    if (fake_media())
        return true;
    switch (kind) {
    case VOICE_SHARE_X11:
        return v->capture_x11;
    case VOICE_SHARE_PORTAL:
        return v->capture_portal;
    case VOICE_SHARE_WINDOWS:
        return v->capture_windows;
    case VOICE_SHARE_MACOS:
        return v->capture_macos;
    default:
        return v->capture_test;
    }
}
bool voice_share_start(voice_client *v, const voice_share_request *request)
{
    if (!request || voice_share_blocked(v) || v->share_state != VOICE_SHARE_IDLE)
        return false;
    v->share_request = *request;
    v->share_state = VOICE_SHARE_STARTING;
    v->share_announced = v->share_started = v->share_capturing = v->share_offered = false;
    v->share_notice[0] = 0;
    v->share_preview_due = 0;
    uint64_t now = 0;
    net_now_ms(&now);
    v->share_until = now + SHARE_CONFIRM_MS;
    ++v->revision;
    return true;
}
void voice_share_stop(voice_client *v)
{
    if (v)
        share_end(v, "");
}
voice_share_state voice_share_status(const voice_client *v)
{
    return v ? v->share_state : VOICE_SHARE_IDLE;
}
const char *voice_share_notice(const voice_client *v)
{
    return v ? v->share_notice : "";
}
voice_frame *voice_share_take_preview(voice_client *v)
{
    if (!v || (v->share_state != VOICE_SHARE_STARTING && v->share_state != VOICE_SHARE_LIVE))
        return NULL;
    if (!fake_media())
        return v->share_capturing ? voice_audio_take_preview(v->audio) : NULL;
    /* Tests: a grey picture a second, with a band that moves. */
    uint64_t now = 0;
    net_now_ms(&now);
    if (now < v->share_preview_due)
        return NULL;
    v->share_preview_due = now + 1000;
    enum { WIDTH = 320, HEIGHT = 180 };
    voice_frame *frame = g_try_new0(voice_frame, 1);
    unsigned char *pixels = frame ? g_try_malloc(WIDTH * HEIGHT * 3) : NULL;
    if (!pixels) {
        g_free(frame);
        return NULL;
    }
    memset(pixels, 96, WIDTH * HEIGHT * 3);
    int left = (int)((now / 1000) * 40 % (WIDTH - 40));
    for (int y = 0; y < HEIGHT; ++y)
        memset(pixels + (y * WIDTH + left) * 3, 255, 40 * 3);
    *frame = (voice_frame){.width = WIDTH, .height = HEIGHT, .rgb = pixels};
    return frame;
}
void voice_listen_screen(voice_client *v, const char *publisher)
{
    if (!v || (publisher && *publisher && !uuid(publisher)))
        return;
    if (strcmp(v->listen_target, publisher ? publisher : "")) {
        snprintf(v->listen_target, sizeof(v->listen_target), "%s", publisher ? publisher : "");
        v->listen_attempts = 0;
        v->listen_next = 0;
    }
}
const char *voice_listen_publisher(const voice_client *v)
{
    return v ? v->listen_server : "";
}
void voice_screen_audio_toggle(void)
{
    screen_output = !screen_output;
    if (active) {
        voice_audio_screen_mute(active->audio, !screen_output);
        ++active->revision;
    }
}
bool voice_screen_audio_enabled(void)
{
    return screen_output;
}
voice_watch_state voice_watch_status(const voice_client *v)
{
    return v ? v->watch_state : VOICE_WATCH_IDLE;
}
const char *voice_watch_publisher(const voice_client *v)
{
    return v ? v->watch_target : "";
}
void voice_watch_size(voice_client *v, int width, int height)
{
    if (v) {
        v->fake_width = width;
        v->fake_height = height;
    }
    /* Any slot may carry the next screen; sizes cost nothing until frames come. */
    for (unsigned slot = 0; v && slot < VOICE_VIDEO_SLOTS; ++slot)
        voice_audio_frame_size(v->audio, slot, width, height);
}
voice_frame *voice_watch_take(voice_client *v)
{
    if (!v || v->watch_slot < 0 || !*v->watch_server || strcmp(v->watch_server, v->watch_target) ||
        v->watch_state != VOICE_WATCH_LIVE)
        return NULL;
    voice_frame *frame =
        fake_media() ? v->fake : voice_audio_take_frame(v->audio, (unsigned)v->watch_slot);
    if (fake_media())
        v->fake = NULL;
    if (frame && frame->generation != v->watch_generation) {
        voice_frame_free(frame);
        return NULL;
    }
    if (frame) {
        snprintf(frame->publisher, sizeof(frame->publisher), "%s", v->watch_server);
        if (!v->watch_live) {
            /* A thumbnail needs one frame: the subscription can go. */
            v->watch_target[0] = 0;
            v->watch_state = VOICE_WATCH_IDLE;
            ++v->revision;
        }
    }
    return frame;
}
voice_client *voice_active(void)
{
    return active;
}
const char *voice_instance(const voice_client *v)
{
    return v ? auth_instance_url(v->auth) : "";
}
void voice_microphone_toggle(void)
{
    microphone = !microphone;
    pressed = false;
    if (active) {
        voice_audio_transmit(active->audio, false);
        ++active->revision;
    }
}
void voice_output_toggle(void)
{
    output = !output;
    voice_client *v = active ? active : tester;
    if (v) {
        voice_audio_output(v->audio, output);
        ++v->revision;
    }
}
bool voice_microphone_enabled(void)
{
    return microphone;
}
bool voice_output_enabled(void)
{
    return output;
}
void voice_ptt(bool down)
{
    pressed = down && settings.push_to_talk && microphone && !tester;
    if (active) {
        if (!pressed)
            voice_audio_transmit(active->audio, false);
        ++active->revision;
    }
}
bool voice_ptt_pressed(void)
{
    return pressed;
}
bool voice_test(voice_client *v, bool enabled)
{
    if (!enabled) {
        if (tester) {
            voice_client *old = tester;
            tester = NULL;
            voice_audio_transmit(old->audio, false);
            if (old != active)
                stop_engine(old);
            else
                voice_audio_configure(old->audio, &settings, false);
            ++old->revision;
        }
        pressed = false;
        return true;
    }
    if (tester)
        voice_test(tester, false);
    v = active ? active : v;
    if (!v || (active && active->state != VOICE_CONNECTED))
        return false;
    tester = v;
    pressed = false;
    voice_audio_transmit(v->audio, false);
    if (v == active)
        return voice_audio_configure(v->audio, &settings, true);
    ++v->epoch;
    v->engine = voice_audio_start(v->audio, v->epoch, &settings,
                                  &(voice_offer_layout){.microphones = 8}, NULL, true);
    if (v->engine)
        voice_audio_output(v->audio, output);
    else
        tester = NULL;
    return v->engine;
}
bool voice_testing(void)
{
    return tester != NULL;
}
void voice_refresh_devices(voice_client *v)
{
    if (active)
        v = active;
    if (v)
        voice_audio_devices(v->audio);
}
const json_t *voice_devices(voice_client *v)
{
    if (active)
        v = active;
    return v ? v->devices : NULL;
}
double voice_level(voice_client *v, bool peak)
{
    if (tester)
        v = tester;
    return v ? (peak ? v->peak : v->rms) : -120;
}
