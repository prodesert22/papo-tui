#ifndef PAPO_VOICE_FRAME_H
#define PAPO_VOICE_FRAME_H
#include <stdint.h>

/* A decoded frame of a shared screen: width * height RGB888 pixels in packed
 * rows. Owned by whoever took it; free it with voice_frame_free. */
typedef struct {
    int width, height;
    unsigned slot;
    uint64_t generation; /* The watch the frame belongs to. */
    char publisher[37];  /* Who shares it, filled by voice_watch_take. */
    unsigned char *rgb;
} voice_frame;
void voice_frame_free(voice_frame *frame);
#endif
