#ifndef PAPO_INBOX_H
#define PAPO_INBOX_H
#include "net/auth/client.h"
typedef struct inbox inbox;
/* Owns bounded JSON copies. Borrows auth; all methods run on the event loop.
 * The history owner alone dispatches/takes REST responses and WS events. */
inbox *inbox_create(auth_client *auth);
void inbox_destroy(inbox *box);
void inbox_reset(inbox *box);
bool inbox_event(inbox *box, const json_t *event);
void inbox_recover(inbox *box);
bool inbox_dispatch(inbox *box);
bool inbox_response(inbox *box, json_t *body, long code, bool uncertain);
bool inbox_pending(const inbox *box);
void inbox_cancel_read(inbox *box);
size_t inbox_dm_count(const inbox *box);
json_t *inbox_dm(const inbox *box, size_t index);
bool inbox_open_dm(inbox *box, const char *user);
bool inbox_close_dm(inbox *box, const char *id);
const char *inbox_opened(const inbox *box);
bool inbox_opening(const inbox *box);
void inbox_opened_clear(inbox *box);
void inbox_resolve_dm(inbox *box, const char *id);
/* Cancel queued opening and ignore late navigation receipts; sent mutations may finish. */
void inbox_cancel_open(inbox *box);
void inbox_refresh(inbox *box);
void inbox_older(inbox *box);
void inbox_retry(inbox *box);
size_t inbox_notification_count(const inbox *box);
json_t *inbox_notification(const inbox *box, size_t index);
size_t inbox_event_count(const inbox *box);
json_t *inbox_notification_event(const inbox *box, size_t index);
bool inbox_has_more(const inbox *box);
size_t inbox_unread(const inbox *box);
/* Activity badges exclude notification records covered by successful reads.
 * The server marks records read when a conversation read is registered. */
bool inbox_has_activity(const inbox *box);
/* The same for the records of one conversation; NULL channel is any. */
bool inbox_channel_activity(const inbox *box, const char *channel);
/* The same, only for records whose conversation listed() accepts; one pass. */
bool inbox_activity_where(const inbox *box,
                          bool (*listed)(const void *context, const char *channel),
                          const void *context);
/* Asked for by the user: views every unread record of channel (NULL: all of
 * this instance), queueing the persisted ones for one PUT read_notification
 * batch, whatever their conversation's read position. Returns how many. */
size_t inbox_mark_read(inbox *box, const char *channel);
void inbox_read_through(inbox *box, const char *channel, const json_t *cursor);
/* Same as inbox_read_through with a borrowed (time, id) read position. */
void inbox_read_until(inbox *box, const char *channel, const char *id, const char *time);
/* Unread notification records in channel at or before (time, id). */
bool inbox_unread_before(const inbox *box, const char *channel, const char *id, const char *time);
/* A conversation read confirmed by the server marks that channel's records at
 * or before (time, id) read there; mirror it so they are not marked again. */
void inbox_server_read(inbox *box, const char *channel, const char *id, const char *time);
bool inbox_preferences_poll(inbox *box);
bool inbox_conversation_muted(const inbox *box, const char *channel);
bool inbox_mute_conversation(inbox *box, const char *channel, int seconds);
/* The notification mode kept on this device for channel, or NULL when the
 * channel syncs it with the server. NULL mode syncs it again. */
const char *inbox_local_notifications(const inbox *box, const char *channel);
bool inbox_set_local_notifications(inbox *box, const char *channel, const char *mode);
/* Known explicit mentions, deduplicated by notification/message promotion.
 * NULL channel counts the whole instance; previews may be truncated. */
size_t inbox_unread_mentions(const inbox *box, const char *channel);
/* Cache bounded display metadata from an already validated active-history/WS
 * message. Borrows input; does not change notification or conversation reads. */
void inbox_observe_message(inbox *box, const json_t *message);
/* Bounded author/time metadata observed in this instance; borrowed JSON. */
json_t *inbox_message_preview(const inbox *box, const char *message_id);
void inbox_view(inbox *box, const char *notification_id, bool event);
void inbox_view_message(inbox *box, const char *message_id);
void inbox_read_conversation(inbox *box, const char *channel_id);
bool inbox_conversation_unseen(const inbox *box, const char *channel_id);
bool inbox_message_viewed(const inbox *box, const char *message_id);
/* The message was deleted while this client was connected. */
bool inbox_message_deleted(const inbox *box, const char *message_id);
size_t inbox_unseen_conversations(const inbox *box);
const char *inbox_notice(const inbox *box);
const char *inbox_presence(const inbox *box, const char *user);
const json_t *inbox_presence_info(const inbox *box, const char *user);
const char *inbox_message_channel(const inbox *box, const char *message_id);
/* Transfers a new WS notification for desktop eligibility. Never snapshots. */
json_t *inbox_take_alert(inbox *box);
uint64_t inbox_revision(const inbox *box);
#endif
