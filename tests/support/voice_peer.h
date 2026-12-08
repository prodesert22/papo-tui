#ifndef PAPO_TEST_VOICE_PEER_H
#define PAPO_TEST_VOICE_PEER_H
/* An in-process webrtcbin peer that plays the Papo server for the voice
 * worker: it answers the client's offer, names each line as the server's
 * answer does and sends only from the outputs bound to lines. */
#define GST_USE_UNSTABLE_API
#include "net/voice/audio.h"
#include <gst/gst.h>
#include <gst/webrtc/webrtc.h>

/* "on-ice-candidate" handler: queues {"line", "candidate"} for the client. */
void voice_peer_ice(GstElement *rtc, guint line, gchar *candidate, gpointer queue);
/* "pad-added" handler: everything the client sends ends in a fakesink. */
void voice_peer_drain(GstElement *rtc, GstPad *pad, gpointer pipeline);
typedef struct {
    const char *output; /* An element whose "src" pad carries RTP. */
    unsigned line;
    /* The SSRC its payloader sends with. The answer announces it, as the
     * server announces each slot's, so the client finds the stream's line. */
    unsigned ssrc;
} voice_peer_sender;
/* Answers offer with senders bound to their lines; msids[i] names line i ("" for
 * none), or when NULL or past count, video lines become papo-video-N in order
 * and audio lines papo-audio-0. */
void voice_peer_answer(GstElement *pipeline, GstElement *rtc, voice_audio *audio, const char *offer,
                       const voice_peer_sender *senders, size_t sender_count,
                       const char *const *msids, size_t msid_count);
#endif
