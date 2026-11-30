#define _POSIX_C_SOURCE 200809L
/* Decode actual channel/DM cursor shapes and exercise model transitions without
 * HTTP sockets. A session fixture permits injecting normal WS message events. */
#include "net/auth/client.h"
static bool fixture_session(const auth_client *client)
{
    return client != NULL;
}
static const char *fixture_url = "", *fixture_user = "";
static const char *fixture_instance(const auth_client *client)
{
    (void)client;
    return fixture_url;
}
static const char *fixture_identity(const auth_client *client)
{
    (void)client;
    return fixture_user;
}
#define auth_has_session fixture_session
#define auth_instance_url fixture_instance
#define auth_user_id fixture_identity
#include "model/conversation/channel_settings.c"
#include "model/conversation/directory.c"
#include "model/conversation/events.c"
#include "model/conversation/history.c"
#include "model/conversation/pagination.c"
#undef auth_has_session
#undef auth_instance_url
#undef auth_user_id
#include <assert.h>
#include <unistd.h>

static const char *channel_id = "00000000-0000-4000-8000-000000000010";
static const char *author_id = "00000000-0000-4000-8000-000000000002";
static const char *latest_id = "00000000-0000-4000-8000-000000000103";
static const char *previous_id = "00000000-0000-4000-8000-000000000102";
static const char *stamp = "2026-10-15T12:00:00Z";
static void member_roles(auth_client *auth)
{
    permissions_reset(auth_permissions(auth));
    history *h = history_create(auth);
    assert(h);
    json_t *user = json_pack("{s:s,s:s,s:[{s:s,s:s}]}", "id", author_id, "username", "Member",
                             "roles", "id", channel_id, "color", "#ff0000");
    assert(user && history_internal_cache_user(h, user, false));
    assert(history_member_color(h, author_id) == 0x1ff0000);
    json_t *presence = json_pack("{s:s,s:s,s:s}", "user_id", author_id, "status", "online",
                                 "nickname", "New name");
    assert(presence && history_internal_presence_event(h, presence));
    assert(history_member_color(h, author_id) == 0x1ff0000);
    json_decref(presence);
    h->pending = AUTHORS;
    h->request_role_events = h->role_events;
    json_t *event = json_pack("{s:s,s:s,s:s}", "type", "role_remove", "user_id", author_id,
                              "role_id", channel_id);
    assert(event && history_internal_role_event(h, event));
    assert(history_member_color(h, author_id) == 0x1ffffff);
    assert(history_internal_cache_user(h, user, false)); /* Delayed pre-event summary. */
    assert(history_member_color(h, author_id) == 0x1ffffff);
    h->pending = NONE;
    assert(history_internal_cache_user(h, user, false)); /* New authoritative summary. */
    assert(history_member_color(h, author_id) == 0x1ff0000);
    assert(!json_object_get(json_object_get(h->users, author_id), "_role_changes"));
    /* An event can precede the first summary for an unresolved author. */
    h->pending = AUTHORS;
    h->request_role_events = h->role_events;
    assert(!json_object_set_new(event, "user_id", json_string(latest_id)));
    assert(!json_object_set_new(event, "role_id", json_string(previous_id)));
    assert(!json_object_set_new(event, "type", json_string("role_add")));
    assert(history_internal_role_event(h, event));
    assert(!json_object_set_new(user, "id", json_string(latest_id)));
    json_t *green = json_pack("{s:s,s:s}", "id", previous_id, "color", "#00ff00");
    assert(green && !json_array_append_new(json_object_get(user, "roles"), green));
    assert(history_internal_cache_user(h, user, false));
    assert(history_member_color(h, latest_id) == 0x1ff0000); /* Other roles survive. */
    assert(!json_object_set_new(event, "type", json_string("role_remove")));
    assert(!json_object_set_new(event, "role_id", json_string(channel_id)));
    assert(history_internal_role_event(h, event));
    assert(history_member_color(h, latest_id) == 0x100ff00);
    assert(history_internal_cache_user(h, user, false));
    assert(history_member_color(h, latest_id) == 0x100ff00);
    size_t bytes = 0;
    const char *id;
    json_t *cached;
    json_object_foreach(h->users, id, cached)
    {
        (void)id;
        bytes += (size_t)json_integer_value(json_object_get(cached, "_cost"));
    }
    assert(bytes == h->user_bytes);
    json_decref(user);
    json_decref(event);
    h->pending = NONE;
    history_destroy(h);
}
static json_t *conversation(const char *read)
{
    return json_pack("{s:s,s:s,s:s,s:i,s:{s:s,s:s},s:s*,s:s*,s:i}", "id", channel_id, "name",
                     "Fixture", "type", "text", "position", 1, "last_message", "id", latest_id,
                     "created_at", stamp, "last_read_message", read, "last_read_at",
                     read ? "2026-10-15T12:01:00Z" : NULL, "unread_count", 99);
}
static history *model(auth_client *auth, json_t *channel)
{
    history *h = history_create(auth);
    assert(h);
    history_enable_r8(h);
    json_t *body = json_pack("{s:[O]}", "channels", channel);
    assert(!json_object_set_new(channel, "permissions", json_array()));
    json_t *identity = json_pack("{s:s,s:[]}", "id", author_id, "roles");
    assert(identity && permissions_identity(auth_permissions(auth), identity,
                                            permissions_event_serial(auth_permissions(auth))));
    assert(body && permissions_update(auth_permissions(auth), PERMISSIONS_CHANNELS, body));
    json_decref(identity);
    assert(history_internal_channels_response(h, body));
    json_decref(body);
    return h;
}
static json_t *message(const char *id)
{
    return json_pack("{s:s,s:s,s:s,s:s,s:s}", "id", id, "channel_id", channel_id, "author_id",
                     author_id, "content", "Visible message", "created_at", stamp);
}
static void persisted_read(auth_client *auth)
{
    char temporary[] = "/tmp/papo-model-read-XXXXXX";
    assert(mkdtemp(temporary));
    const char *environment = getenv("XDG_STATE_HOME");
    char *previous = environment ? strdup(environment) : NULL;
    assert(!environment || previous);
    assert(setenv("XDG_STATE_HOME", temporary, 1) == 0);
    fixture_url = "https://first.example.test/papo";
    fixture_user = author_id;
    json_t *channel = conversation(NULL);
    assert(channel);
    json_object_set_new(channel, "last_read_message", json_null());
    json_object_set_new(channel, "last_read_at", json_null());
    history *h = model(auth, channel);
    assert(history_channel_unread(h, history_channel(h, 0)));
    assert(history_select(h, 0));
    h->want_messages = false;
    json_t *body = json_pack("{s:s,s:[o],s:b}", "channel_id", channel_id, "messages",
                             message(latest_id), "has_more", false);
    assert(body && history_internal_messages_response(h, body));
    json_decref(body);
    assert(!history_channel_unread(h, history_channel(h, 0)));
    history_destroy(h); /* Graceful close flushes without needing another poll. */
    h = model(auth, channel);
    assert(!history_channel_unread(h, history_channel(h, 0)));
    assert(history_channel_unread(NULL, history_channel(h, 0))); /* Backend still stale. */
    history_destroy(h);
    json_object_set_new(channel, "last_read_message", json_string(previous_id));
    h = model(auth, channel);
    assert(!history_channel_unread(h, history_channel(h, 0)));
    history_destroy(h);
    fixture_url = "https://second.example.test/papo";
    h = model(auth, channel);
    assert(history_channel_unread(h, history_channel(h, 0)));
    history_destroy(h);
    fixture_url = "https://first.example.test/papo";
    fixture_user = channel_id;
    h = model(auth, channel);
    assert(history_channel_unread(h, history_channel(h, 0)));
    history_destroy(h);
    fixture_user = author_id;
    json_object_set_new(json_object_get(channel, "last_message"), "id",
                        json_string("00000000-0000-4000-8000-000000000104"));
    h = model(auth, channel);
    assert(history_channel_unread(h, history_channel(h, 0))); /* New message while closed. */
    history_destroy(h);
    json_decref(channel);
    fixture_url = fixture_user = "";
    char path[512];
    snprintf(path, sizeof(path), "%s/papo-tui/read-cursors.json", temporary);
    assert(unlink(path) == 0);
    snprintf(path, sizeof(path), "%s/papo-tui/read-cursors.lock", temporary);
    assert(unlink(path) == 0);
    snprintf(path, sizeof(path), "%s/papo-tui", temporary);
    assert(rmdir(path) == 0);
    assert(rmdir(temporary) == 0);
    assert((previous ? setenv("XDG_STATE_HOME", previous, 1) : unsetenv("XDG_STATE_HOME")) == 0);
    free(previous);
}
static void manual_read_answer(history *h, long code)
{
    snprintf(h->read_channel, sizeof(h->read_channel), "%s", channel_id);
    snprintf(h->read_message, sizeof(h->read_message), "%s", latest_id);
    snprintf(h->read_time, sizeof(h->read_time), "%s", stamp);
    h->read_manual = true;
    json_array_clear(h->mark_reads); /* As the dispatcher took it. */
    history_internal_read_response(h, code);
}
/* Marcar como lido: the conversation and its notifications, queued once and
 * never sent again; a vanished message reconciles the list instead. */
static void user_mark_read(auth_client *auth)
{
    json_t *channel = conversation(previous_id);
    json_object_set_new(channel, "last_read_at", json_string("2026-10-15T11:59:00Z"));
    history *h = model(auth, channel);
    assert(history_channel_unread(h, history_channel(h, 0)));
    json_t *latest = message(latest_id);
    inbox_observe_message(history_inbox(h), latest);
    json_decref(latest);
    json_t *event = json_pack("{s:s,s:s,s:s,s:s,s:s}", "type", "new_notification", "id",
                              "00000000-0000-4000-8000-000000004002", "message_id", latest_id,
                              "user_id", author_id, "message_content", "Mention");
    assert(event && inbox_event(history_inbox(h), event));
    json_decref(event);
    assert(inbox_channel_activity(history_inbox(h), channel_id));
    assert(!inbox_channel_activity(history_inbox(h), "00000000-0000-4000-8000-000000000011"));
    assert(history_conversation_unread(h, channel_id));
    assert(history_mark_read(h, channel_id));
    assert(json_array_size(h->mark_reads) == 1);
    /* A client that cannot start the request now, as this fixture's, keeps the
     * read waiting in line: it was never sent, so nothing failed. */
    assert(!history_internal_mark_dispatch(h));
    assert(json_array_size(h->mark_reads) == 1 && !h->mark_failed && !h->read_manual);
    assert(!*history_notice(h, HISTORY_NOTICE_MUTATION, NULL));
    /* The live notification is viewed at once; the read waits for the server. */
    assert(!inbox_channel_activity(history_inbox(h), channel_id));
    assert(history_channel_unread(h, history_channel(h, 0)));
    assert(history_mark_read(h, channel_id) && json_array_size(h->mark_reads) == 1);
    manual_read_answer(h, 204);
    assert(!history_conversation_unread(h, channel_id));
    assert(!history_mark_read(h, channel_id) && !history_mark_read(h, NULL));
    assert(!*history_notice(h, HISTORY_NOTICE_MUTATION, NULL));
    history_destroy(h);

    h = model(auth, channel);
    assert(history_mark_read(h, NULL) && json_array_size(h->mark_reads) == 1);
    manual_read_answer(h, 500);
    assert(!strcmp(history_notice(h, HISTORY_NOTICE_MUTATION, NULL),
                   "Leitura não confirmada pelo servidor. Marque como lido novamente."));
    assert(!h->read_manual && !h->mark_failed && !json_array_size(h->mark_reads));
    assert(history_channel_unread(h, history_channel(h, 0))); /* Nothing is resent. */
    history_internal_notice(h, HISTORY_NOTICE_MUTATION, "");
    h->want_channels = false;
    manual_read_answer(h, 404);
    assert(h->want_channels && !*history_notice(h, HISTORY_NOTICE_MUTATION, NULL));
    history_destroy(h);
    json_decref(channel);
}
/* The server tab follows the lists: a notification of a channel missing from
 * them lights nothing, one of a listed channel does, and so does one not tied
 * to any conversation yet. A deleted message's notification counts for nothing. */
static void listed_notifications(auth_client *auth)
{
    json_t *channel = conversation(latest_id);
    history *h = model(auth, channel);
    assert(!history_instance_unread(h));
    const char *gone = "00000000-0000-4000-8000-000000000099";
    json_t *elsewhere = message("00000000-0000-4000-8000-000000000201");
    json_object_set_new(elsewhere, "channel_id", json_string(gone));
    inbox_observe_message(history_inbox(h), elsewhere);
    json_decref(elsewhere);
    json_t *event = json_pack("{s:s,s:s,s:s,s:s,s:s}", "type", "new_notification", "id",
                              "00000000-0000-4000-8000-000000004201", "message_id",
                              "00000000-0000-4000-8000-000000000201", "user_id", author_id,
                              "message_content", "Elsewhere");
    assert(event && inbox_event(history_inbox(h), event));
    assert(inbox_has_activity(history_inbox(h)) && !history_instance_unread(h));
    json_object_set_new(event, "id", json_string("00000000-0000-4000-8000-000000004202"));
    json_object_set_new(event, "message_id", json_string("00000000-0000-4000-8000-000000000202"));
    assert(inbox_event(history_inbox(h), event));
    assert(history_instance_unread(h)); /* No conversation known for it yet. */
    json_decref(event);
    event = json_pack("{s:s,s:s,s:s}", "type", "message_delete", "id",
                      "00000000-0000-4000-8000-000000000202", "channel_id", channel_id);
    assert(event && inbox_event(history_inbox(h), event));
    json_decref(event);
    assert(inbox_message_deleted(history_inbox(h), "00000000-0000-4000-8000-000000000202"));
    assert(!history_instance_unread(h) && !inbox_unread_mentions(history_inbox(h), NULL));
    history_destroy(h);
    json_decref(channel);
}
/* Your own latest message is not unread, and a known read message time wins
 * over last_read_at, which only bounds it. */
static void own_and_known_reads(auth_client *auth, json_t *channel)
{
    fixture_user = author_id;
    history *h = model(auth, channel);
    assert(history_channel_unread(h, history_channel(h, 0)));
    json_object_set_new(json_object_get(history_channel(h, 0), "last_message"), "author_id",
                        json_string(author_id));
    assert(!history_channel_unread(h, history_channel(h, 0)));
    assert(history_channel_unread(NULL, history_channel(h, 0)));
    history_destroy(h);
    json_object_set_new(channel, "last_read_at", json_string("2026-10-15T12:01:00Z"));
    h = model(auth, channel);
    assert(!history_channel_unread(h, history_channel(h, 0)));
    json_t *read = message(previous_id);
    json_object_set_new(read, "created_at", json_string("2026-10-15T11:58:00Z"));
    inbox_observe_message(history_inbox(h), read);
    json_decref(read);
    assert(history_channel_unread(h, history_channel(h, 0)));
    history_destroy(h);
    json_object_set_new(channel, "last_read_at", json_string("2026-10-15T11:59:00Z"));
    fixture_user = "";
}
int main(void)
{
    assert(curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK);
    auth_client *auth = auth_create();
    assert(auth);
    /* Matching UUID is authoritative despite old notifications, stale counts
     * or a different last_read_at. This must also hold in a fresh process. */
    json_t *channel = conversation(latest_id);
    assert(channel);
    assert(!history_channel_unread(NULL, channel));
    json_object_set_new(channel, "last_read_at", json_string("2026-10-15T11:59:00Z"));
    assert(!history_channel_unread(NULL, channel));
    history *first = model(auth, channel), *restart = model(auth, channel);
    history *failed = model(auth, channel);
    failed->selected = 0;
    failed->failed = MESSAGES;
    history_internal_status(failed, "Sem permissão para ler este canal.");
    json_t *metadata = json_pack("{s:[O]}", "channels", channel);
    assert(metadata && history_internal_channels_response(failed, metadata));
    assert(!strcmp(history_notice(failed, HISTORY_NOTICE_READ, NULL),
                   "Sem permissão para ler este canal."));
    assert(failed->failed == MESSAGES);
    json_decref(metadata);
    history_destroy(failed);
    assert(!strcmp(history_channel_notifications(first, channel_id), "only_mentions"));
    json_t *preference = history_channel(first, 0);
    json_object_set_new(preference, "notification_settings", json_stringn("off\0extra", 9));
    assert(!history_channel_notifications(first, channel_id));
    json_object_set_new(preference, "notification_settings", json_string("off"));
    assert(!strcmp(history_channel_notifications(first, channel_id), "off"));
    json_object_del(preference, "notification_settings");
    json_t *event = json_pack("{s:s,s:s,s:s,s:s,s:s}", "type", "new_notification", "id",
                              "00000000-0000-4000-8000-000000004001", "message_id", previous_id,
                              "user_id", author_id, "message_content", "Old notification");
    assert(event && inbox_event(history_inbox(first), event));
    json_decref(event);
    /* A live event is activity, but without a server record it is not a
     * notification-center item. */
    assert(inbox_has_activity(history_inbox(first)));
    assert(inbox_unread(history_inbox(first)) == 0);
    /* A read cursor clears activity and reads notifications before it. A
     * delayed copy of an old WS message must not resurrect it. */
    json_t *old = message(previous_id);
    inbox_observe_message(history_inbox(first), old);
    history_internal_notification_reads(first);
    assert(!history_instance_unread(first));
    assert(!inbox_has_activity(history_inbox(first)));
    json_object_set_new(old, "type", json_string("message"));
    assert(inbox_event(history_inbox(first), old));
    assert(!history_instance_unread(first));
    /* A newer message lights the tab through its channel in the list. */
    json_object_set_new(old, "id", json_string("00000000-0000-4000-8000-000000000104"));
    assert(history_event(first, old, auth_context_generation(auth)));
    assert(history_instance_unread(first));
    json_decref(old);
    assert(history_channel_unread(first, history_channel(first, 0)));
    assert(!history_channel_unread(restart, history_channel(restart, 0)));
    history_destroy(first);
    history_destroy(restart);
    json_object_set_new(channel, "last_read_message", json_string(previous_id));
    assert(history_channel_unread(NULL, channel)); /* Distinct ID, even equal timestamp. */
    /* The read message was deleted after the latest one: the backend moved
     * last_read_at with it, so the older latest message is read. */
    json_object_set_new(channel, "last_read_at", json_string("2026-10-15T12:01:00Z"));
    assert(!history_channel_unread(NULL, channel));
    json_object_set_new(channel, "last_read_at", json_string("2026-10-15T11:59:00Z"));
    own_and_known_reads(auth, channel);
    json_object_set_new(channel, "last_read_message", json_null());
    json_object_set_new(channel, "last_read_at", json_null());
    assert(history_channel_unread(NULL, channel));
    json_object_set_new(channel, "last_read_at", json_string("2026-10-15T11:59:59Z"));
    assert(history_channel_unread(NULL, channel));
    json_object_set_new(channel, "last_read_at", json_string("2026-10-15T12:00:00Z"));
    assert(!history_channel_unread(NULL, channel));
    json_object_set_new(channel, "last_read_at", json_string("2026-10-15T08:00:01-04:00"));
    assert(!history_channel_unread(NULL, channel));
    json_object_set_new(json_object_get(channel, "last_message"), "created_at",
                        json_string("2026-10-15T12:00:00.123457Z"));
    json_object_set_new(channel, "last_read_at", json_string("2026-10-15T12:00:00.123456Z"));
    assert(history_channel_unread(NULL, channel)); /* Preserve backend microseconds. */
    json_object_set_new(channel, "last_message", json_null());
    assert(!history_channel_unread(NULL, channel)); /* No latest message: no badge. */
    json_decref(channel);
    channel = conversation(previous_id);
    json_object_set_new(channel, "type", json_string("category"));
    assert(!history_channel_unread(NULL, channel));
    json_decref(channel);

    /* A successful recent GET covers the latest message locally, but listing
     * does not read on the server: reaching the latest message registers it
     * with PUT /channels/{id}/read. A lagging metadata response must not
     * resurrect the badge during this session. The backend cursor is stale:
     * it was read before the latest message existed. */
    channel = conversation(previous_id);
    json_object_set_new(channel, "last_read_at", json_string("2026-10-15T11:59:00Z"));
    history *h = model(auth, channel);
    assert(history_select(h, 0));
    h->want_messages = false;
    json_t *body = json_pack("{s:s,s:[o],s:b}", "channel_id", channel_id, "messages",
                             message(latest_id), "has_more", false);
    assert(body && history_internal_messages_response(h, body));
    json_decref(body);
    assert(!history_channel_unread(h, history_channel(h, 0)) && !*h->read_attempt);
    history_read_visible(h, latest_id);
    assert(!strcmp(h->read_visible, latest_id));
    history_read_visible(h, NULL);
    snprintf(h->read_channel, sizeof(h->read_channel), "%s", channel_id);
    snprintf(h->read_message, sizeof(h->read_message), "%s", latest_id);
    snprintf(h->read_time, sizeof(h->read_time), "%s", stamp);
    history_internal_read_response(h, 204);
    assert(!strcmp(history_internal_str(history_channel(h, 0), "last_read_message"), latest_id));
    history_read_visible(h, latest_id);
    assert(!*h->read_visible); /* No retry loop. */
    body = json_pack("{s:[O]}", "channels", channel);
    assert(body && history_internal_channels_response(h, body));
    json_decref(body);
    assert(!history_channel_unread(h, history_channel(h, 0)));
    restart = model(auth, channel);
    assert(history_channel_unread(restart, history_channel(restart, 0)));
    history_destroy(restart); /* No local cursor crosses models or sessions. */
    body = json_pack("{s:s,s:[o],s:b}", "channel_id", channel_id, "messages", message(previous_id),
                     "has_more", false);
    h->older = true;
    /* Match the immutable cursor captured by the REST dispatcher. */
    snprintf(h->page_id, sizeof(h->page_id), "%s", latest_id);
    snprintf(h->page_time, sizeof(h->page_time), "%s", stamp);
    assert(body && history_internal_messages_response(h, body));
    json_decref(body);
    assert(!strcmp(history_internal_str(json_object_get(h->read_messages, channel_id), "id"),
                   latest_id));
    h->older = false;
    json_object_set_new(channel, "last_read_message", json_string(latest_id));
    body = json_pack("{s:[O]}", "channels", channel);
    assert(body && history_internal_channels_response(h, body));
    json_decref(body);
    assert(!history_channel_unread(h, history_channel(h, 0)) && history_message_count(h) == 2);
    history_destroy(h);
    /* Reopening with this same backend snapshot stays read, without any local
     * acknowledgements, seen maps or serialized notification state. */
    h = model(auth, channel);
    assert(!history_channel_unread(h, history_channel(h, 0)));
    assert(history_select(h, 0));
    h->want_messages = false;
    event = message("00000000-0000-4000-8000-000000000104");
    json_object_set_new(event, "type", json_string("message"));
    assert(history_event(h, event, auth_context_generation(auth)));
    json_decref(event);
    assert(history_channel_unread(h, history_channel(h, 0)));
    history_read_visible(h, "00000000-0000-4000-8000-000000000104");
    assert(*h->read_visible);
    history_read_visible(h, NULL);
    assert(!*h->read_visible); /* Scroll/focus cancellation. */
    h->failed = AUTHORS;
    history_read_visible(h, "00000000-0000-4000-8000-000000000104");
    assert(*h->read_visible); /* Author lookup failure must not block reading. */
    history_read_visible(h, NULL);
    h->failed = MESSAGES;
    history_read_visible(h, "00000000-0000-4000-8000-000000000104");
    assert(!*h->read_visible);
    h->failed = NONE;
    /* A background request must preserve a manual retry of a failed page. */
    h->failed = MESSAGES;
    h->pending = INBOX;
    assert(history_retry(h));
    assert(h->retry_requested && !h->want_messages);
    h->pending = NONE;
    history_poll(h);
    assert(!h->retry_requested && h->failed == NONE);
    h->want_messages = false;
    /* Ctrl+R during a background read or inbox refresh is deferred, not lost. */
    h->pending = CHANNEL_READ;
    assert(history_retry(h) && h->retry_requested);
    h->retry_requested = false;
    h->pending = MESSAGES; /* A history load already reads again. */
    assert(history_retry(h) && !h->retry_requested);
    h->pending = NONE;
    history_active(h, false);
    history_read_visible(h, "00000000-0000-4000-8000-000000000104");
    assert(!*h->read_visible);
    history_destroy(h);
    json_decref(channel);

    /* Real DM response shape: nullable last_message and independent count. */
    json_t *dm = json_pack("{s:s,s:{s:s,s:s},s:s,s:O,s:s,s:s,s:i}", "id", channel_id, "user", "id",
                           author_id, "username", "Recipient", "created_at", stamp, "last_message",
                           json_null(), "last_read_message", latest_id, "last_read_at", stamp,
                           "unread_count", 99);
    h = history_create(auth);
    assert(h);
    history_enable_r8(h);
    event = json_pack("{s:s,s:O}", "type", "dm_update", "dm", dm);
    assert(event && inbox_event(history_inbox(h), event));
    json_decref(event);
    assert(!history_channel_unread(h, history_channel(h, 0)));
    json_t *last = json_pack("{s:s,s:s}", "id", latest_id, "created_at", stamp);
    json_object_set_new(dm, "last_message", last);
    event = json_pack("{s:s,s:O}", "type", "dm_update", "dm", dm);
    assert(event && inbox_event(history_inbox(h), event));
    json_decref(event);
    assert(!history_channel_unread(h, history_channel(h, 0)));
    json_object_set_new(dm, "last_read_message", json_string(previous_id));
    event = json_pack("{s:s,s:O}", "type", "dm_update", "dm", dm);
    assert(event && inbox_event(history_inbox(h), event));
    json_decref(event);
    assert(history_channel_unread(h, history_channel(h, 0)));
    assert(history_select(h, 0));
    h->want_messages = false;
    body = json_pack("{s:s,s:[o],s:b}", "channel_id", channel_id, "messages", message(latest_id),
                     "has_more", false);
    assert(body && history_internal_messages_response(h, body));
    json_decref(body);
    assert(!history_channel_unread(h, history_channel(h, 0)));
    /* A stale dm_update also cannot resurrect a read conversation. */
    event = json_pack("{s:s,s:O}", "type", "dm_update", "dm", dm);
    assert(event && inbox_event(history_inbox(h), event));
    json_decref(event);
    assert(!history_channel_unread(h, history_channel(h, 0)));
    assert(history_channel_unread(NULL, history_channel(h, 0)));
    /* A generation change discards reading state not bound to an identity. */
    ++h->context;
    history_poll(h);
    assert(json_object_size(h->read_messages) == 0);
    history_destroy(h);
    json_decref(dm);
    persisted_read(auth);
    user_mark_read(auth);
    listed_notifications(auth);
    member_roles(auth);
    auth_destroy(auth);
    curl_global_cleanup();
    puts("Cursor badges: backend startup, successful reads, stale metadata, older pages, author "
         "failures, DMs and context isolation passed");
    return 0;
}
