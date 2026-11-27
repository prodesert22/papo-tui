#ifndef PAPO_HARDWARE_ACCELERATION_H
#define PAPO_HARDWARE_ACCELERATION_H
#include <stdbool.h>
/* Whether this device's graphics card may decode video; the profile persists
 * it and it is on until told otherwise. Read where a decoder is chosen, so a
 * change serves the next video opened. Without a card or a driver that takes
 * the format, the processor decodes whatever this says. */
void hardware_acceleration_set(bool allowed);
bool hardware_acceleration_get(void);
#endif
