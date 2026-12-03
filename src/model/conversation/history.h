#ifndef PAPO_HISTORY_H
#define PAPO_HISTORY_H
#include "model/assets/catalog.h"
#include "model/notifications/inbox.h"
#include "model/text/mentions.h"
#include "net/auth/client.h"
#include "net/voice/client.h"

#define HISTORY_CHANNEL_LIMIT 500
#define HISTORY_MESSAGE_LIMIT 1000
/* Messages per history request; the server answers 30 when limit is absent. */
#define HISTORY_PAGE_LIMIT 100
#define HISTORY_BYTE_LIMIT (4U * 1024U * 1024U)
/* Spoiler attachments a session remembers as shown. */
#define HISTORY_REVEALED_LIMIT 4096

typedef struct history history;
typedef enum {
    HISTORY_NOTICE_READ,
    HISTORY_NOTICE_EVENT,
    HISTORY_NOTICE_MUTATION,
    HISTORY_NOTICE_COUNT
} history_notice_kind;
/* Owns all JSON models; borrows the auth client. One active conversation;
 * recently shown ones are kept in a bounded cache while realtime is connected.
 * Returned objects/strings are borrowed until poll, event, confirmation,
 * selection, reload or destroy. Callers retain anchors by UUID, not pointer. */
history *history_create(auth_client *auth);
voice_client *history_voice(history *h); /* Borrowed, owned by this instance's model. */
/* Valid live embed updates also invalidate media in inactive conversations. */
void history_set_media_updates(history *h, void (*update)(void *, const json_t *), void *context);
void history_destroy(history *h);
chat_assets *history_assets(history *h);
bool history_message_webhook(const json_t *message);
const char *history_message_author(const history *h, const json_t *message);
/* A connection owns the model; views borrow it. Inactive contexts keep only
 * metadata and never request message history. R8 is opt-in for old probes. */
void history_enable_r8(history *h);
inbox *history_inbox(history *h);
void history_active(history *h, bool active);
void history_activity(history *h);
bool history_poll(history *h);
/* Copies a confirmed Message. Merges only the active channel/current
 * generation, with definitive ID deduplication and bounded memory. No HTTP. */
bool history_confirm(history *h, json_t *message, uint64_t generation);
/* Borrows event; stores owned copies only where needed for concurrent reads.
 * Never reads an inactive channel's history. */
bool history_event(history *h, const json_t *event, uint64_t generation);
void history_recover(history *h);
/* Instance-scoped message references and interaction requests. Borrowed JSON. */
json_t *history_find_message(history *h, const char *id);
void history_reference_request(history *h, const char *id);
const char *history_reference_notice(history *h);
uint64_t history_reference_revision(history *h);
bool history_jump(history *h, const char *id);
/* A known message timestamp allows a bounded cursor lookup in the active channel. */
bool history_jump_at(history *h, const char *id, const char *created_at);
/* hint bounds the target from above, such as the time of its notification:
 * one page usually contains it, otherwise scanning starts from that page. */
bool history_jump_near(history *h, const char *id, const char *hint);
void history_cancel_jump(history *h);
const char *history_jump_error(history *h);
bool history_take_jump(history *h, char id[37]);
bool history_reaction_valid(const json_t *emoji);
bool history_reaction_equal(const json_t *a, const json_t *b);
bool history_reaction_mine(const json_t *message, const json_t *emoji);
/* Queue one mutation through the shared asynchronous REST owner. DELETE is
 * checked locally from the shared permission model, then by the server.
 * content is copied. Results are consumed once and scoped to the active channel/session. */
bool history_edit_message(history *h, const char *message, const char *content);
bool history_delete_message(history *h, const char *message);
/* Every queued or sent edit settles once, with success only for a validated
 * 200; the result outlives a channel change so the UI can recover the text. */
bool history_take_edit_result(history *h, char message[37], bool *success);
/* The edit of message waiting for or awaiting its server answer in the open
 * channel. content borrows the submitted text until the next poll. History
 * keeps the server's version; the UI shows this text over it meanwhile. */
bool history_pending_edit(history *h, const char *message, const char **content);
bool history_react(history *h, const char *message, const json_t *emoji, bool remove);
/* Spoilers: attachments the sender marked (spoiler: true) or named SPOILER_,
 * and the spoilers of a message's text (model/text/spoiler.h). They stay
 * hidden until the reader shows them, and showing one lasts while the
 * conversation stays open: leaving it, or this account's session ending,
 * hides them again. Nothing is sent to the server. Shown ones carry
 * "_papo_revealed" (attachments) or "_papo_text_revealed" (messages). */
#define HISTORY_SPOILERS SIZE_MAX           /* Every spoiler of the message. */
#define HISTORY_SPOILER_TEXT (SIZE_MAX - 1) /* The spoilers of its text. */
/* Shows the attachment at that index of "attachments", the text or all of
 * them; true when something was hidden. */
bool history_reveal_spoilers(history *h, const char *message, size_t which);
/* Hides again every spoiler of the message; true when one was shown. */
bool history_hide_spoilers(history *h, const char *message);
bool history_attachment_spoiler(const json_t *attachment);
bool history_spoiler_hidden(const json_t *attachment);
bool history_spoiler_shown(const json_t *attachment);
bool history_text_spoilers(const json_t *message);
bool history_text_hidden(const json_t *message);
void history_reactors_open(history *h, const char *message);
void history_reactors_close(history *h);
void history_reactors_more(history *h);
json_t *history_reactors(history *h);
const char *history_reactors_notice(history *h);
bool history_interactions_retry(history *h);
bool history_recovering(const history *h);
uint64_t history_insertions(const history *h);
void history_reload_channels(history *h);
/* Where the reader was in a conversation, kept with its cached window. */
typedef struct {
    char anchor[37], block[128];
    size_t offset;
    bool at_end;
} history_reading;
/* Shows channel: a cached window opens at once without a request, unless new
 * messages arrived while it was closed; otherwise the latest page loads. */
bool history_select(history *h, size_t channel);
/* The reading position of the open conversation, cached with it when another
 * one is selected. */
void history_keep_reading(history *h, const history_reading *reading);
/* A message of a closed conversation was confirmed or changed outside the
 * realtime events: its cached window fetches the latest messages on return. */
void history_conversation_changed(history *h, const char *channel);
/* After history_select: true when the window came from the cache, with the
 * reading position to restore. */
bool history_restored_reading(const history *h, history_reading *reading);
/* Metadata remains available internally even for channels hidden in the rail. */
bool history_channel_visible(const history *h, size_t index);
permission_decision history_permission(const history *h, channel_permission permission);
void history_recent(history *h);
/* Queue pages through the existing REST dispatcher, even while an auxiliary
 * read is pending. Failures require history_retry(), with no automatic replay. */
void history_older(history *h);
void history_newer(history *h);
/* Returns true when retrying in place; false when reloading the recent page
 * or channel list, so the view can reset its anchor deliberately. */
bool history_retry(history *h);
size_t history_channel_count(const history *h);
json_t *history_channel(const history *h, size_t index);
/* Reconcile backend cursors with locally saved successful reads, scoped to
 * the normalized instance URL and verified account UUID. NULL h checks only
 * the backend snapshot. Notifications/counts do not override reading. */
bool history_channel_unread(const history *h, const json_t *channel);
/* Where reading stopped in channel, as (created_at, id): the later of this
 * device's read and the server's cursor. Borrowed strings; false when unknown. */
bool history_read_position(const history *h, const json_t *channel, const char **id,
                           const char **time);
/* For the selected conversation: the read position and latest message captured
 * when it was selected, before this visit read anything. Borrowed strings;
 * false when either is unknown. */
bool history_opening(const history *h, const char **read_id, const char **read_time,
                     const char **last_id, const char **last_time);
/* Notification preference changes share the authenticated, non-replayed REST queue.
 * Menus can address an inactive channel without reading its history. */
/* The effective mode: the one kept on this device when the channel does not
 * sync, otherwise the server's. Setting it on such a channel never calls the
 * server. */
const char *history_channel_notifications(const history *h, const char *channel);
bool history_set_channel_notifications(history *h, const char *channel, const char *mode);
/* Channels sync their notification mode with the server by default. */
bool history_channel_notifications_synced(const history *h, const char *channel);
bool history_set_channel_notifications_synced(history *h, const char *channel, bool synced);
/* Fetches the channel list again in the background for preferences saved on
 * other devices; the server sends no event for them. */
bool history_refresh_channel_settings(history *h);
bool history_channel_notifications_pending(const history *h);
bool history_instance_unread(const history *h);
/* The conversation has news or unread notifications: what Marcar como lido clears. */
bool history_conversation_unread(const history *h, const char *channel);
/* Asked for by the user: registers the read of channel up to its newest message
 * and marks its notifications read, or every listed conversation and every
 * notification of the instance for NULL. Each read is sent once, in turn,
 * through the request budget; failures are reported and never repeated.
 * False when there was nothing to mark. */
bool history_mark_read(history *h, const char *channel);
/* Schedule a coalesced read of the active, actually visible latest message.
 * NULL cancels a queued read when the view loses visibility/focus. */
void history_read_visible(history *h, const char *message_id);
size_t history_selected(const history *h);
size_t history_message_count(const history *h);
json_t *history_message(const history *h, size_t index);
/* Changes when the loaded active conversation is cleared or updated. */
uint64_t history_message_revision(history *h, size_t index);
uint64_t history_messages_revision(const history *h);
/* Borrowed instance-scoped summaries. Directory reads are dispatched by the
 * history owner through the same REST queue, never by the popup. */
/* Owned GLib string; caller g_free(). Comparison only, never wire identity. */
char *history_search_normalize(const char *text);
bool history_maintain(history *h, uint64_t now);
void history_users_active(history *h, bool active);
void history_members_active(history *h, bool active);
void history_users_retry(history *h);
/* Pages through the directory again; loaded entries stay listed meanwhile. */
void history_users_refresh(history *h);
/* Opening a panel reuses a directory completed less than a minute ago, since
 * presence, role and nickname changes arrive as events; otherwise refreshes. */
#define USERS_REUSE_MS 60000U
void history_users_open(history *h);
size_t history_user_count(const history *h);
bool history_users_complete(const history *h);
uint64_t history_users_revision(const history *h);
json_t *history_user(const history *h, size_t index);
/* The people of the active DM, the other one first and then the signed-in
 * user; NULL outside a DM and past them. A missing summary is cached from
 * the DM or the session, without reading the server directory. */
json_t *history_dm_participant(history *h, size_t index);
const char *history_users_notice(const history *h);
/* The user list is loaded and usable, or still loading; neither after a failure. */
bool history_users_ready(const history *h);
bool history_users_loading(const history *h);
const char *history_mention_name(void *context, const char *id);
const char *history_author(const history *h, const char *id);
unsigned history_member_color(const history *h, const char *id);
const char *history_author_username(const history *h, const char *id);
const char *history_status(const history *h);
/* Independent latest read, event and mutation notices. Empty text clears that context. */
const char *history_notice(const history *h, history_notice_kind kind, uint64_t *revision);
const char *history_event_compact(const history *h);
/* Copies remote labels into a bounded buffer; render with text_label(). */
void history_typing_text(const history *h, char *text, size_t capacity);
/* Actual editor mutation only. Nonblocking WS, throttled per active channel. */
void history_typing_activity(history *h);
bool history_loading(const history *h);
/* -1: older page, +1: newer page, 0: no queued/in-flight pagination. */
int history_paging_direction(const history *h);
bool history_has_more(const history *h);
bool history_has_newer(const history *h);
bool history_evicted(const history *h);
/* UUID validation protects endpoint interpolation. */
bool history_uuid(const char *value);
#endif
