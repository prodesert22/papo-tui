#ifndef PAPO_SESSION_STORE_H
#define PAPO_SESSION_STORE_H
#include "config/profiles.h"
#include "net/auth/client.h"

typedef struct session_store session_store;
/* Owns private public-state descriptors and an optional asynchronous desktop
 * credential provider. config_directory is borrowed and defines the scope. */
session_store *session_store_create(const profile_config *config, bool restore);
void session_store_destroy(session_store *store);
/* Keeps one saved session per account of an instance URL, so two accounts of
 * the same server are saved side by side. Runs completions and watches every
 * borrowed client bound to a saved session; the active client is bound once it
 * has a session. Call before auth_poll in login/history; cancellation and
 * destruction must unwatch clients. */
bool session_store_poll(session_store *store, auth_client *active);
/* Binds a client restored from session_store_take_resume to the slot that
 * snapshot came from. */
void session_store_watch(session_store *store, auth_client *client, unsigned slot);
void session_store_unwatch(session_store *store, auth_client *client);
/* The newest saved instance, or the newest remembered URL. */
const char *session_store_last_url(const session_store *store);
/* The saved session to open at startup: the one used last (see view_state),
 * else the newest. Returns its URL and, in slot, the slot whose snapshot
 * session_store_take_resume will name; "" when no URL is remembered. */
const char *session_store_open_url(const session_store *store, unsigned *slot);
const char *session_store_notice(const session_store *store);
bool session_store_restoring(const session_store *store);
/* Transfers an owned secret snapshot, wipe with auth_session_free. url borrows
 * the instance of that snapshot until the store is destroyed; slot identifies
 * where it was saved, for session_store_watch; client is the one already bound
 * to that slot (a retried offline server), or NULL at startup. */
char *session_store_take_resume(session_store *store, const char **url, unsigned *slot,
                                auth_client **client);
void session_store_cancel_resume(session_store *store);
/* The client is bound to a slot whose credential may be restored. */
bool session_store_saved(const session_store *store, const auth_client *client);
/* User id of the session saved in the client's slot, known even while its
 * server cannot be reached; "" when unbound or never learned. */
const char *session_store_account(const session_store *store, const auth_client *client);
/* Reads the client's saved session again; session_store_take_resume returns it
 * once the provider answers. False when there is nothing to retry. */
bool session_store_retry(session_store *store, auth_client *client);
/* Forgets the saved session of the client's account on its instance: unbinds
 * the client, deletes its credential and the remembered URL. */
void session_store_forget(session_store *store, auth_client *client);
/* Ascending creation order of a bound client's slot, for restoring tab order. */
unsigned session_store_order(const session_store *store, const auth_client *client);
#endif
