#ifndef PAPO_VIEW_STATE_H
#define PAPO_VIEW_STATE_H
#include <jansson.h>
#include <stdbool.h>
#include <stddef.h>

/* The conversation last shown by each account on each server, and which of
 * them was used last. Public identifiers only: normalized instance URLs, user
 * ids and conversation UUIDs. Stored privately beside the read cursors and
 * atomically replaced; failures leave the previous state.
 *
 * account is the signed-in user's id. An entry recorded before accounts were
 * kept has none and answers for any account of its URL until that account
 * records its own; "" as account asks for any account of the URL. */
bool view_state_validate(json_t *root);
/* Records conversation (a UUID, or "" when none is open) as the last one of
 * account on url, and that pair as the most recently used. */
bool view_state_save(const char *url, const char *account, const char *conversation);
/* Copies the last conversation of account on url, or "" when unknown. */
void view_state_conversation(const char *url, const char *account, char conversation[37]);
/* Index of the most recently used among the count pairs urls[i]/accounts[i],
 * or SIZE_MAX when none of them was recorded. */
size_t view_state_latest(const char *const *urls, const char *const *accounts, size_t count);
#endif
