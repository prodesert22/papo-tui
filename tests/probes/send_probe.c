#define _POSIX_C_SOURCE 200809L
#include "app/outbox.h"
#include "net/clock.h"
#include "net/rate_limit.h"
#include <curl/curl.h>
#include <glib.h>
#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static void tick(auth_client *session, outbox *box, unsigned milliseconds)
{
    struct timespec pause = {.tv_nsec = 1000000};
    uint64_t start, now;
    if (!net_now_ms(&start))
        exit(2);
    do {
        auth_poll(session);
        if (box)
            outbox_poll(box);
        g_usleep((gulong)(pause.tv_sec * 1000000 + pause.tv_nsec / 1000));
        if (!net_now_ms(&now))
            exit(2);
    } while (now - start < milliseconds);
}

static bool finish(auth_client *session, outbox *box, uint64_t id)
{
    uint64_t start, now;
    if (!net_now_ms(&start))
        return false;
    while (true) {
        outbox_operation operation;
        bool ready = outbox_get_operation(box, id, &operation);
        if (!ready && !auth_busy(session))
            return false;
        if (ready && operation.state != OUTBOX_QUEUED && operation.state != OUTBOX_SENDING &&
            !auth_busy(session))
            return true;
        tick(session, box, 1);
        if (!net_now_ms(&now) || now - start > 20000)
            return false;
    }
}

static const char *setting(const char *name, const char *fallback)
{
    const char *value = g_getenv(name);
    return value ? value : fallback;
}

int main(int argc, char **argv)
{
    if (argc < 3 || !setlocale(LC_ALL, "") || curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK)
        return 1;
    auth_client *session = auth_create();
    if (!session)
        return 1;
    const char *mode = argv[2],
               *channel = setting("PAPO_SEND_CHANNEL", "00000000-0000-4000-8000-000000000003");
    const char *second_channel =
        setting("PAPO_SEND_SECOND_CHANNEL", "00000000-0000-4000-8000-000000000004");
    const char *text = setting("PAPO_SEND_TEXT", "Olá, ação!\nSegunda linha.");
    if (!strcmp(mode, "grapheme"))
        text = "cafe";
    if (!strcmp(mode, "emoji-append"))
        text = "🙂";
    auth_start(session, argv[1], setting("PAPO_PROBE_USERNAME", "josé"),
               setting("PAPO_PROBE_PASSWORD", "Synthetic!123"),
               setting("PAPO_PROBE_SERVER_PASSWORD", ""));
    while (auth_busy(session))
        tick(session, NULL, 1);
    uint64_t permission_start = 0, permission_now = 0;
    net_now_ms(&permission_start);
    do {
        auth_poll(session);
        g_usleep(1000);
        net_now_ms(&permission_now);
    } while (permissions_channel(auth_permissions(session), channel, PERMISSION_SEND_MESSAGES) ==
                 PERMISSION_UNKNOWN &&
             permission_now - permission_start < 10000 && auth_has_session(session));
    outbox *box = outbox_create(session);
    if (!box)
        return 1;
    uint64_t id = 0, second_id = 0;
    if (!strcmp(mode, "empty"))
        text = " \n\t";
    bool saved = outbox_set_draft(box, channel, text);
    const char *paths = g_getenv("PAPO_SEND_FILES");
    if (paths) {
        gchar **files = g_strsplit(paths, "\n", -1);
        for (size_t i = 0; files[i]; ++i) {
            attachment_file *file = attachment_import(files[i], NULL, NULL);
            saved &= file && outbox_add_attachment(box, channel, file);
            attachment_unref(file);
        }
        g_strfreev(files);
    }
    /* Indexes of the draft files to mark as spoilers, then every file's state
     * as the draft reports it before the send takes them. */
    json_t *draft_spoilers = json_array();
    const char *marks = g_getenv("PAPO_SEND_SPOILERS");
    const GPtrArray *drafted = outbox_attachments(box, channel);
    if (marks && drafted) {
        gchar **indexes = g_strsplit(marks, ",", -1);
        for (size_t i = 0; indexes[i]; ++i) {
            guint64 index = g_ascii_strtoull(indexes[i], NULL, 10);
            guint64 file =
                index < drafted->len ? attachment_id(g_ptr_array_index(drafted, (guint)index)) : 0;
            /* Marking twice is harmless; a SPOILER_ name refuses unmarking. */
            saved &= outbox_set_attachment_spoiler(box, channel, file, true) &&
                     outbox_set_attachment_spoiler(box, channel, file, true);
        }
        g_strfreev(indexes);
    }
    for (guint i = 0; drafted && i < drafted->len; ++i) {
        guint64 file = attachment_id(g_ptr_array_index(drafted, i));
        bool marked = outbox_attachment_spoiler(box, channel, file);
        json_array_append_new(draft_spoilers, json_boolean(marked));
        if (marked && outbox_set_attachment_spoiler(box, channel, file, false) &&
            !outbox_set_attachment_spoiler(box, channel, file, true))
            saved = false;
    }
    outbox_submit_result submitted =
        !strcmp(mode, "read") ? OUTBOX_EMPTY : outbox_submit(box, channel, false, &id);
    /* An accepted send empties the draft; a new text of the same channel waits
     * behind the first instead of being refused. It is cancelled here so each
     * mode still observes a single send. */
    bool queued_behind = false;
    if (id && strcmp(mode, "files-uncertain-append") && strcmp(mode, "sequence")) {
        outbox_set_draft(box, channel, "Segundo envio");
        uint64_t waiting = 0;
        outbox_operation behind;
        queued_behind = outbox_submit(box, channel, false, &waiting) == OUTBOX_ACCEPTED &&
                        outbox_get_operation(box, waiting, &behind) &&
                        behind.state == OUTBOX_QUEUED && outbox_pending(box, channel) &&
                        outbox_cancel(box, waiting) && outbox_forget(box, waiting);
        outbox_set_draft(box, channel, "");
    }
    if (id && paths) {
        gchar **files = g_strsplit(paths, "\n", -1);
        for (size_t i = 0; files[i]; ++i)
            g_file_set_contents(files[i], "changed after submit", -1, NULL);
        g_strfreev(files);
    }
    const char *later = g_getenv("PAPO_SEND_LATER_FILE");
    if (later) {
        attachment_file *file = attachment_import(later, NULL, NULL);
        saved &= file && outbox_add_attachment(box, channel, file);
        attachment_unref(file);
    }
    bool need_confirmation = false;
    int withdrawn = -1;
    int exit_code = 0;
    unsigned count = 0;
    json_t *last_message = NULL;
    if (id) {
        if (!strcmp(mode, "queued-cancel") || !strcmp(mode, "withdraw-sending")) {
            while (net_rate_try_acquire() == 1) {
            }
            outbox_poll(box);
            auth_poll(session);
            if (!strcmp(mode, "withdraw-sending"))
                withdrawn = (int)outbox_withdraw(box, id);
            else
                outbox_cancel(box, id);
        } else {
            outbox_poll(box);
            if (!strcmp(mode, "append") || !strcmp(mode, "replace") || !strcmp(mode, "restore") ||
                !strcmp(mode, "grapheme") || !strcmp(mode, "emoji-append") ||
                !strcmp(mode, "channels"))
                tick(session, box, 40);
            /* The editor is already empty: typing continues a new draft. */
            if (!strcmp(mode, "append") || !strcmp(mode, "emoji-append"))
                outbox_set_draft(box, channel, " continuação");
            if (!strcmp(mode, "restore")) {
                outbox_set_draft(box, channel, "Rascunho alterado");
                char edited[OUTBOX_TEXT_BYTES];
                snprintf(edited, sizeof(edited), "%s continuação", text);
                outbox_set_draft(box, channel, edited);
            }
            if (!strcmp(mode, "replace"))
                outbox_set_draft(box, channel, "Outro rascunho");
            if (!strcmp(mode, "grapheme"))
                outbox_set_draft(box, channel, "cafe\xcc\x81");
            if (!strcmp(mode, "cancel")) {
                const char *received = g_getenv("PAPO_SEND_RECEIVED_FILE");
                uint64_t start, now;
                if (!received || !net_now_ms(&start)) {
                    exit_code = 2;
                    goto cleanup;
                }
                /* The mock creates this marker after receiving the complete
                 * multipart and holds its response until teardown. */
                while (!g_file_test(received, G_FILE_TEST_EXISTS)) {
                    tick(session, box, 1);
                    if (!net_now_ms(&now) || now - start > 5000) {
                        fputs("Timed out waiting for the mock's send receipt\n", stderr);
                        exit_code = 2;
                        goto cleanup;
                    }
                }
                if (getenv("PAPO_SEND_WITHDRAW"))
                    withdrawn = (int)outbox_withdraw(box, id);
                else
                    outbox_cancel(box, id);
            }
            /* A queued send leaves the queue without any request. */
            if (!strcmp(mode, "withdraw-queued")) {
                uint64_t waiting = 0;
                outbox_set_draft(box, channel, "Removida da fila");
                outbox_submit(box, channel, false, &waiting);
                withdrawn = (int)outbox_withdraw(box, waiting);
                if (outbox_get_operation(box, waiting, &(outbox_operation){0}))
                    withdrawn = -2;
            }
            /* The second send of the channel stays queued while the first is
             * in flight and is dispatched only after its result. */
            if (!strcmp(mode, "sequence")) {
                outbox_set_draft(box, channel, "Segundo envio");
                outbox_submit(box, channel, false, &second_id);
                tick(session, box, 100);
                outbox_operation first, waiting;
                queued_behind = outbox_get_operation(box, id, &first) &&
                                first.state == OUTBOX_SENDING &&
                                outbox_get_operation(box, second_id, &waiting) &&
                                waiting.state == OUTBOX_QUEUED;
            }
            if (!strcmp(mode, "channels")) {
                outbox_set_draft(box, second_channel, "Texto do canal B");
                outbox_submit(box, second_channel, false, &second_id);
            }
        }
        finish(session, box, id);
        if (!strcmp(mode, "files-uncertain-append"))
            need_confirmation =
                outbox_submit(box, channel, false, NULL) == OUTBOX_CONFIRM_DUPLICATION;
        if (second_id)
            finish(session, box, second_id);
        if (!strcmp(mode, "retry")) {
            need_confirmation = outbox_retry(box, id, false, NULL) == OUTBOX_CONFIRM_DUPLICATION;
            outbox_retry(box, id, true, &second_id);
            if (second_id)
                finish(session, box, second_id);
        }
        if (!strcmp(mode, "rate")) {
            for (unsigned i = 0; i < 30; ++i) {
                outbox_operation confirmed;
                json_t *message = outbox_take_confirmed(box, &confirmed);
                if (message) {
                    ++count;
                    json_decref(last_message);
                    last_message = message;
                }
                if (i < 29) {
                    outbox_set_draft(box, channel, text);
                    outbox_submit(box, channel, false, &second_id);
                    if (second_id)
                        finish(session, box, second_id);
                }
            }
        }
    }
    if (!strcmp(mode, "context")) {
        auth_cancel(session);
        auth_start(session, setting("PAPO_SEND_NEW_URL", argv[1]),
                   setting("PAPO_PROBE_USERNAME", "josé"),
                   setting("PAPO_PROBE_PASSWORD", "Synthetic!123"), "");
        while (auth_busy(session))
            tick(session, box, 1);
        outbox_poll(box);
    }
    outbox_operation operation = {0}, second = {0};
    bool result_ready = outbox_get_operation(box, id, &operation);
    bool second_ready = second_id && outbox_get_operation(box, second_id, &second);
    if (strcmp(mode, "rate")) {
        outbox_operation confirmed;
        json_t *message;
        while ((message = outbox_take_confirmed(box, &confirmed))) {
            ++count;
            json_decref(last_message);
            last_message = message;
        }
    }
    const char *draft = outbox_draft(box, channel, NULL),
               *other = outbox_draft(box, second_channel, NULL);
    json_t *result = json_pack(
        "{s:b,s:i,s:b,s:b,s:i,s:I,s:i,s:I,s:b,s:b,s:b,s:i,s:s,s:s}", "saved", saved, "submit",
        (int)submitted, "queued_behind", queued_behind, "result_ready", result_ready, "state",
        (int)operation.state, "id", (json_int_t)id, "status", (int)operation.status, "second_id",
        (json_int_t)second_id, "second_ready", second_ready, "transmitted", operation.transmitted,
        "need_confirmation", need_confirmation, "confirmed_count", (int)count, "draft",
        draft ? draft : "", "second_draft", other ? other : "");
    json_object_set_new(result, "second_state", json_integer((json_int_t)second.state));
    json_object_set_new(result, "withdrawn", json_integer(withdrawn));
    json_object_set_new(result, "session", json_boolean(auth_has_session(session)));
    const GPtrArray *files = outbox_attachments(box, channel);
    json_object_set_new(result, "draft_files", json_integer(files ? files->len : 0));
    json_object_set_new(result, "draft_spoilers", draft_spoilers);
    draft_spoilers = NULL;
    json_object_set_new(result, "content", json_string(result_ready ? operation.content : ""));
    json_object_set_new(result, "operation_files",
                        json_integer(result_ready ? (json_int_t)operation.file_count : 0));
    if (last_message)
        json_object_set(result, "message", last_message);
    if (!strcmp(mode, "read")) {
        char endpoint[160];
        snprintf(endpoint, sizeof(endpoint), "/channels/%s/messages?order=desc", channel);
        if (auth_get_json(session, endpoint)) {
            while (auth_busy(session))
                tick(session, box, 1);
            long status = 0;
            json_t *history = auth_take_response(session, &status, NULL);
            json_object_set_new(result, "read_status", json_integer(status));
            if (history) {
                json_object_set(result, "history", history);
                json_decref(history);
            }
        }
    }
    json_dumpf(result, stdout, JSON_COMPACT);
    putchar('\n');
    json_decref(result);
cleanup:
    json_decref(draft_spoilers);
    json_decref(last_message);
    outbox_destroy(box);
    auth_destroy(session);
    curl_global_cleanup();
    return exit_code;
}
