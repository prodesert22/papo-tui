#ifndef PAPO_HARDWARE_ACCELERATION_H
#define PAPO_HARDWARE_ACCELERATION_H
#include <stdbool.h>
/* Whether this device's graphics card may decode the videos played and, in
 * voice calls, decode the screens watched and size and encode the one shared;
 * the profile persists it and it is on until told otherwise. Read where a
 * decoder or an encoder is chosen, so a change serves the next video or
 * screen. Without a card or a driver that takes the format, the processor
 * does the work whatever this says. */
void hardware_acceleration_set(bool allowed);
bool hardware_acceleration_get(void);
#endif
