#ifndef PAPO_OUTBOX_H
#define PAPO_OUTBOX_H

#include "net/auth/client.h"

#define OUTBOX_DRAFT_LIMIT 64
#define OUTBOX_OPERATION_LIMIT 32
#define OUTBOX_TEXT_BYTES 8193
#define OUTBOX_TEXT_LIMIT 2048

typedef enum {
    OUTBOX_QUEUED,
    OUTBOX_SENDING,
    OUTBOX_CONFIRMED,
    OUTBOX_FAILED,
    OUTBOX_UNCERTAIN
} outbox_state;
typedef enum {
    OUTBOX_ACCEPTED,
    OUTBOX_EMPTY,
    OUTBOX_BUSY,
    OUTBOX_CONFIRM_DUPLICATION,
    OUTBOX_NO_SESSION,
    OUTBOX_FULL,
    OUTBOX_INVALID,
    OUTBOX_FORBIDDEN,
    OUTBOX_PERMISSIONS_PENDING
} outbox_submit_result;
typedef enum {
    OUTBOX_WITHDRAW_NONE,      /* Unknown, confirmed or not cancellable now. */
    OUTBOX_WITHDRAW_DEQUEUED,  /* Left the queue before any request. */
    OUTBOX_WITHDRAW_CANCELLED, /* The request was cancelled before the server had it. */
    OUTBOX_WITHDRAW_UNCERTAIN, /* Cancelled after transmission: kept as uncertain. */
    OUTBOX_WITHDRAW_DISCARDED  /* A failed or uncertain send was forgotten. */
} outbox_withdraw_result;
typedef struct outbox outbox;
typedef struct {
    uint64_t id, generation, draft_revision;
    outbox_state state;
    long status;
    const char *channel_id, *content, *reply_to; /* Borrowed until update/removal/destruction. */
    bool transmitted, cancelled;
    int64_t submitted_at; /* Wall-clock seconds when the send was accepted locally. */
    size_t file_count;
} outbox_operation;

/* Borrows auth_client, which must outlive the outbox. All calls use the event
 * loop thread. This is the sole consumer of send receipts for the session.
 * Text and reply drafts of the verified account are saved privately for the
 * next run after a pause in typing and when destroyed, and removed when the
 * account signs out; files stay in memory. No networking threads or
 * automatic mutation replay. */
outbox *outbox_create(auth_client *session);
void outbox_destroy(outbox *box);
/* Explicit logout/context destruction must reset or destroy the outbox. */
void outbox_reset(outbox *box);
/* Authenticated identities gate access. Failed revalidation freezes drafts;
 * only the same verified instance/account may restore them in memory. */
const char *outbox_draft(outbox *box, const char *channel_id, uint64_t *revision);
bool outbox_set_draft(outbox *box, const char *channel_id, const char *content);
/* Reply metadata is owned by the per-conversation draft, independently of text. */
bool outbox_set_reply(outbox *box, const char *channel_id, const char *reply_to);
const char *outbox_reply(outbox *box, const char *channel_id);
/* Borrowed array, elements owned by the draft. Add retains one file reference. */
const GPtrArray *outbox_attachments(outbox *box, const char *channel_id);
bool outbox_add_attachment(outbox *box, const char *channel_id, attachment_file *file);
bool outbox_remove_attachment(outbox *box, const char *channel_id, guint64 file_id);
/* Whether a draft file goes as a spoiler: marked here, or named SPOILER_,
 * which the server always marks (attachment_spoiler_name). The mark stays with
 * the file in the draft and in a failed send's retry. */
bool outbox_attachment_spoiler(outbox *box, const char *channel_id, guint64 file_id);
/* False when the file is not in the draft, or when unmarking a SPOILER_ name. */
bool outbox_set_attachment_spoiler(outbox *box, const char *channel_id, guint64 file_id,
                                   bool spoiler);
/* Accepted text, reply and files leave the draft at once (optimistic send).
 * Sends of a channel with one already queued or in flight wait behind it. */
outbox_submit_result outbox_submit(outbox *box, const char *channel_id,
                                   bool accept_possible_duplicate, uint64_t *operation_id);
/* Retries the captured text, preserving the current editor, and replaces the
 * failed operation. An uncertain result requires explicit acknowledgement of
 * possible duplication. */
outbox_submit_result outbox_retry(outbox *box, uint64_t operation_id,
                                  bool accept_possible_duplicate, uint64_t *new_operation_id);
/* Call after auth_poll(). Dispatches a bounded queue one request at a time. */
void outbox_poll(outbox *box);
bool outbox_cancel(outbox *box, uint64_t operation_id);
/* Removes a send at the user's request: a queued one leaves the queue, the one
 * in flight is cancelled and dropped unless the server may already have it,
 * and a failed or uncertain one is forgotten. Never touches the editor draft. */
outbox_withdraw_result outbox_withdraw(outbox *box, uint64_t operation_id);
bool outbox_get_operation(outbox *box, uint64_t operation_id, outbox_operation *operation);
/* Operations of channel not yet confirmed by the server (queued, sending, failed or
 * uncertain), oldest first, for optimistic history entries. Values borrow text. */
size_t outbox_unconfirmed(outbox *box, const char *channel, outbox_operation *operations,
                          size_t limit);
bool outbox_latest(outbox *box, const char *channel_id, outbox_operation *operation);
/* Whether the channel has any send queued or in flight. */
bool outbox_pending(outbox *box, const char *channel_id);
/* Transfers one confirmed Message reference to the caller for merge by ID.
 * Channel and generation are returned in operation. Caller json_decref(). */
json_t *outbox_take_confirmed(outbox *box, outbox_operation *operation);
/* Release the confirmed text after the caller merges/discards its Message. */
void outbox_reconciled(outbox *box, uint64_t operation_id);
bool outbox_forget(outbox *box, uint64_t operation_id);
const char *outbox_operation_notice(const outbox_operation *operation);

#endif
