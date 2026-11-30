#ifndef PAPO_CHANNEL_ORDER_H
#define PAPO_CHANNEL_ORDER_H
#include <jansson.h>
#include <stddef.h>
/* Puts a server's channels in the order they are shown: first the channels of
 * no category, then each category followed by its channels. A channel belongs
 * to the category its parent_id names. Without one, as every channel created
 * before the field existed, it belongs to the category before it by position,
 * which is how the backend describes those channels; the same holds when the
 * named category is not in the list. Categories, and the channels of a group,
 * keep the order of their positions.
 *
 * In the result the category of a channel is therefore the nearest category
 * before it. channels holds borrowed objects and is reordered in place; above
 * HISTORY_CHANNEL_LIMIT entries it is only sorted by position. */
void channel_order(const json_t **channels, size_t count);
/* The category the entry at index is shown under in an ordered array; NULL for
 * a category and for a channel of no category. */
const json_t *channel_order_category(const json_t *const *channels, size_t count, size_t index);
/* The category in channels that channel names in its parent_id, or NULL. */
const json_t *channel_order_parent(const json_t *const *channels, size_t count,
                                   const json_t *channel);
#endif
