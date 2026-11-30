#include "config/hardware_acceleration.h"
#include <stdatomic.h>
static atomic_bool allowed_now = true;
void hardware_acceleration_set(bool allowed)
{
    atomic_store(&allowed_now, allowed);
}
bool hardware_acceleration_get(void)
{
    return atomic_load(&allowed_now);
}
