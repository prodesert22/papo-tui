#ifndef PAPO_TEST_VOICE_STANDINS_H
#define PAPO_TEST_VOICE_STANDINS_H
/* Stand-ins for the VA-API video elements the voice worker prefers: vah264dec,
 * vavp9dec, vah264enc and vapostproc. CI has no video card, so each is a bin
 * registered under the real element's name that wraps the software element doing
 * the same work, and a test makes it behave as a card that works, will not
 * open, breaks after some frames or swallows them. */
#include <stdbool.h>

typedef enum {
    STANDIN_WORK,         /* Passes everything. */
    STANDIN_REFUSE_START, /* NULL to READY fails, as a driver that does not open. */
    STANDIN_FAIL_AFTER,   /* Passes count buffers, then errors. */
    STANDIN_SILENT,       /* Takes every buffer and sends nothing. */
} voice_standin_mode;

/* After gst_init. Registers vah264dec, vavp9dec, vah264enc and vapostproc. False, with nothing
 * registered, when an element they wrap is not installed. Calling it again is harmless. */
bool voice_standins_register(void);
/* How every instance of the element named factory behaves from now on, live ones included;
 * count is how many buffers pass before STANDIN_FAIL_AFTER fails. Each call starts the count
 * over, for the instances that exist too. A name that is not a stand-in is ignored. */
void voice_standin_mode_set(const char *factory, voice_standin_mode mode, unsigned count);
unsigned voice_standin_instances(const char *factory); /* Created since the last reset. */
unsigned voice_standin_buffers(const char *factory);   /* Buffers that entered its instances. */
/* The last value given to a property of an instance, as text; NULL when it was never set.
 * The caller frees it with g_free. */
char *voice_standin_property(const char *factory, const char *property);
void voice_standins_reset(void); /* Every mode back to WORK; counts and recorded values cleared. */
#endif
