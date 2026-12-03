#ifndef PAPO_MESSAGE_BLOCKS_H
#define PAPO_MESSAGE_BLOCKS_H
#include "model/assets/catalog.h"
#include "model/text/mentions.h"
#include "net/auth/client.h"
#include "ui/input/text.h"
#include <ncurses.h>
#define MESSAGE_MEDIA_LABEL 512
#define MESSAGE_COLUMNS 3
#define MESSAGE_AVATAR_PIXELS 48
#define MESSAGE_EMOJI_PIXELS 48
/* Owned presentation, borrowed input JSON only during construction. Stable
 * block keys and Unicode offsets survive reflow and inserts in other blocks. */
typedef struct {
    char id[37], message[37], label[MESSAGE_MEDIA_LABEL], mime[32], role[12];
    auth_media_kind kind;
    /* video marks every item played by the media player; audio refines it to
     * sound-only attachments, which have no history preview or download. */
    bool video, audio, size_known, full_width;
    /* Still picture that opens the video player; drawn with a play mark. */
    bool player_cover;
    bool svg;       /* An SVG attachment, rasterized by the image pipeline. */
    bool clip;      /* Silent looping video drawn in place, like a GIF. */
    char url[1024]; /* Public https address of a GIF linked in the text, else empty. */
    int64_t size_bytes;
    int source_width, source_height;
    char original_file_name[MESSAGE_MEDIA_LABEL];
    char moderation[32], created_at[64], thumbnail_id[37];
    uint64_t version;
    unsigned position; /* Position within the message, independent of resource identity. */
} message_media;
typedef struct {
    char key[128];
    char *text;
    size_t offset;
    int x, width;
    bool bold, muted, link;
    unsigned char *highlight;
    size_t highlight_length;
    /* Owned, or NULL without links: for each scalar of text, as in
     * highlight, the address that its bare link opens. The addresses are
     * borrowed from the blocks of the message. */
    const char **links;
} message_segment;
typedef struct {
    int index, row, height, x, width;
} message_media_region;
typedef struct {
    uint32_t id;
    int x;
    int pixels, row; /* Nonzero pixels: enlarged icon, repeated for each occupied row. */
    size_t offset;
    char key[128];
} message_icon_region;
typedef struct {
    int x, y;                  /* Position in the message; neighboring tiles can share y. */
    int tile_width, tile_rows; /* Nonzero only on the first row of a tile. */
    message_segment segments[MESSAGE_COLUMNS];
    int count;
    bool card, top, bottom;
    int card_width;
    unsigned color;
    message_media_region media[2];
    int media_count;
    message_icon_region *icons;
    size_t icon_count;
    text_icon_painter icon_painter;
    void *icon_context;
    bool header, reaction;
    bool code; /* A line of a code block: drawn on the block background. */
    int indent;
} message_row;
typedef void (*message_media_measure)(void *context, const message_media *item, int available_width,
                                      int *width, int *height);
typedef struct {
    int row, x, width;
    size_t index;
    bool mine;
} message_reaction_region;
/* Download button of a file card; index is the position in the message's
 * "attachments" array. Coordinates follow message_reaction_region. */
typedef struct {
    int row, x, width;
    size_t index;
} message_file_region;
/* A spoiler attachment not shown yet: its card covers rows from row, and a
 * click anywhere on them shows it. The [ Mostrar ] button, when the card has
 * room for it (button_width > 0), sits at button_x on button_row. index is the
 * position in the message's "attachments" array. */
typedef struct {
    int row, rows, width, button_row, button_x, button_width;
    size_t index;
} message_spoiler_region;
typedef struct {
    message_reaction_region reactions[20];
    size_t reaction_count;
    message_file_region *files;
    size_t file_count;
    message_spoiler_region *spoilers;
    size_t spoiler_count;
    message_row *rows;
    size_t count, capacity;
    int height; /* Physical rows after wrapping image tiles. */
    message_media *media;
    size_t media_count;
    message_media_measure measure;
    void *measure_context;
    mention_resolver resolver;
    void *resolver_context;
    bool self_mention;
    text_icon_resolver icon_resolver;
    text_icon_painter icon_painter;
    void *icon_context;
    char **links; /* Owned addresses of the bare links in the text. */
    size_t link_count;
} message_blocks;
void message_reaction_label(chat_assets *assets, const json_t *emoji, char *label, size_t capacity);
/* "2.46 KB" style size shown in file cards. */
void message_file_size_label(int64_t bytes, char *label, size_t capacity);
uint64_t message_media_version(const json_t *entry);
/* Adjacent messages can share a header only within the same channel and
 * author identity, sent at most one hour apart. Webhook display overrides
 * remain distinct. */
bool message_same_author(const json_t *previous, const json_t *message);
/* How the history shows messages: the display settings of the account on the
 * active server tab. Process-wide, like the app mode. */
typedef enum {
    MESSAGE_DENSITY_COMPACT,
    MESSAGE_DENSITY_NORMAL,
    MESSAGE_DENSITY_COMFORTABLE
} message_density;
typedef struct {
    message_density density;
    bool timestamps, avatars;
} message_display;
message_display message_display_get(void);
/* True when the display changed; cached layouts must then be rebuilt. */
bool message_display_set(message_display display);
/* Changes with every message_display_set that changed something. */
uint64_t message_display_revision(void);
bool message_blocks_build(message_blocks *out, json_t *message, const char *author,
                          const char *reply, int width, bool graphics);
bool message_blocks_build_sized(message_blocks *out, json_t *message, const char *author,
                                const char *reply, int width, bool graphics,
                                message_media_measure measure, void *context);
bool message_blocks_build_mentions(message_blocks *out, json_t *message, const char *author,
                                   const char *reply, int width, bool graphics,
                                   mention_resolver resolver, void *context, const char *self);
bool message_blocks_build_sized_mentions(message_blocks *out, json_t *message, const char *author,
                                         const char *reply, int width, bool graphics,
                                         message_media_measure measure, void *measure_context,
                                         mention_resolver resolver, void *resolver_context,
                                         const char *self);
void message_blocks_free(message_blocks *out);
bool message_blocks_build_visual(message_blocks *out, json_t *message, const char *author,
                                 const char *reply, int width, bool graphics,
                                 message_media_measure measure, void *measure_context,
                                 mention_resolver resolver, void *resolver_context,
                                 const char *self, text_icon_resolver icons,
                                 text_icon_painter painter, void *icon_context, bool continuation);
void message_row_draw(WINDOW *window, const message_row *row, int y, int x, int width, int pair,
                      int accent, unsigned author_color);
#endif
