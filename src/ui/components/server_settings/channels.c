#include "model/conversation/channel_order.h"
#include "model/text/translation.h"
#include "ui/components/server_settings/private.h"

/* Canais: create, edit, reorder and delete channels, move them between
 * categories, and each role's access to a channel (manage_channels). A new
 * name, topic, place or category of a channel is a draft until its form is
 * saved; the list shows the place meanwhile. */
enum {
    NAME,
    TYPE,
    TOPIC,
    SAVE,
    UP,
    DOWN,
    CATEGORY,
    DELETE_ITEM,
    PERMISSION,
    UNLINK,
    ADD_ROLE,
    LINK
};
static const char *const types[3] = {"text", "voice", "category"};
static const char *const type_labels[3] = {N_("Texto"), N_("Voz"), N_("Categoria")};
static const char *const flag_keys[PERMISSION_CHANNEL_COUNT] = {"read_channel", "send_messages",
                                                                "delete_messages", "connect_voice"};
static const char *const flag_labels[PERMISSION_CHANNEL_COUNT] = {
    N_("Ler o canal"), N_("Enviar mensagens"), N_("Excluir mensagens"), N_("Entrar em chamadas")};
#define CHANNEL_MAX 500

static int by_position(const void *a, const void *b)
{
    const json_t *x = *(const json_t *const *)a, *y = *(const json_t *const *)b;
    json_int_t p = json_integer_value(json_object_get(x, "position")),
               q = json_integer_value(json_object_get(y, "position"));
    return p < q ? -1 : p > q ? 1 : strcmp(admin_str(x, "id"), admin_str(y, "id"));
}
static const json_t *selected_channel(server_settings *s)
{
    return *s->selected ? json_object_get(server_admin_channels(s->model), s->selected) : NULL;
}
static bool is_category(const json_t *channel)
{
    return !strcmp(admin_str(channel, "type"), "category");
}
static int position(const json_t *channel)
{
    return (int)json_integer_value(json_object_get(channel, "position"));
}
/* The channels in list order, as the conversation list groups them. With the
 * draft, the selected channel is where its drafted move leaves it and the
 * others where the server will then have them: it closes the gap the moved
 * channel leaves, so those between the two places shift by one towards it.
 * Owner: whoever opens the view, which closes it. */
typedef struct {
    json_t *copies[CHANNEL_MAX];
    const json_t *list[CHANNEL_MAX];
    size_t count, copied;
} channel_view;
static void view_close(channel_view *view)
{
    for (size_t i = 0; i < view->copied; ++i)
        json_decref(view->copies[i]);
    view->copied = 0;
}
static void view_open(server_settings *s, channel_view *view, bool draft)
{
    view->count = view->copied = 0;
    const char *id;
    json_t *channel;
    json_object_foreach((json_t *)server_admin_channels(s->model), id, channel)
    {
        (void)id;
        if (view->count < CHANNEL_MAX)
            view->list[view->count++] = channel;
    }
    const json_t *moved = draft && s->move_to ? selected_channel(s) : NULL;
    bool ok = moved != NULL;
    int from = moved ? position(moved) : 0, to = s->move_to;
    for (size_t i = 0; ok && i < view->count; ++i) {
        json_t *copy = json_copy((json_t *)view->list[i]);
        if (!copy) {
            ok = false;
            break;
        }
        view->copies[view->copied++] = copy;
        int place = position(view->list[i]);
        if (view->list[i] == moved) {
            place = to;
            if (s->move_category)
                ok = !json_object_set_new(
                    copy, "parent_id", *s->move_parent ? json_string(s->move_parent) : json_null());
        } else if (from < place && place <= to)
            --place;
        else if (to <= place && place < from)
            ++place;
        ok = ok && !json_object_set_new(copy, "position", json_integer(place));
    }
    if (ok)
        for (size_t i = 0; i < view->count; ++i)
            view->list[i] = view->copies[i];
    else
        /* Without the draft, or the memory for it, the list is the server's. */
        view_close(view);
    channel_order(view->list, view->count);
}
static size_t view_find(const channel_view *view, const char *id)
{
    for (size_t i = 0; i < view->count; ++i)
        if (!strcmp(admin_str(view->list[i], "id"), id))
            return i;
    return SIZE_MAX;
}
/* The position that leaves the channel now at from right before or right after
 * the one at anchor, given how the server closes the gap. */
static int beside(int from, int anchor, bool after)
{
    return after ? (from > anchor ? anchor + 1 : anchor) : (from > anchor ? anchor : anchor - 1);
}
/* Where a move puts a channel. parent as server_admin_channel_move takes it,
 * borrowed from the view it was worked out in. */
typedef struct {
    int to;
    const char *parent;
} channel_move;
/* One step up or down for the entry at index. A channel moves within its
 * category and, at the edge, into the neighbouring one; its category is always
 * named, so the result does not depend on where other channels sit by
 * position. A category moves past the nearest entry that tells a group apart
 * by position: another category, or a channel that names none and so belongs
 * to the one before it. */
static bool step(const channel_view *view, size_t index, bool up, channel_move *move)
{
    const json_t *const *list = view->list;
    size_t count = view->count;
    const json_t *channel = list[index];
    int from = position(channel);
    if (is_category(channel)) {
        const json_t *flat[CHANNEL_MAX];
        memcpy(flat, list, count * sizeof(*flat));
        qsort(flat, count, sizeof(*flat), by_position);
        size_t at = 0;
        while (at < count && flat[at] != channel)
            ++at;
        const json_t *target = NULL;
        for (size_t i = at; !target && (up ? i-- > 0 : ++i < count);)
            if (is_category(flat[i]) || !channel_order_parent(flat, count, flat[i]))
                target = flat[i];
        if (!target)
            return false;
        move->parent = NULL;
        move->to = beside(from, position(target), !up);
        return move->to != from;
    }
    const json_t *own = channel_order_category(list, count, index);
    const json_t *neighbour =
        up ? (index ? list[index - 1] : NULL) : (index + 1 < count ? list[index + 1] : NULL);
    if (!neighbour)
        return false;
    if (!is_category(neighbour)) {
        move->parent = own ? admin_str(own, "id") : "";
        move->to = beside(from, position(neighbour), !up);
        return true;
    }
    if (up) {
        /* Above is its own category: it joins the end of the group before. */
        const json_t *previous = NULL;
        for (size_t i = index - 1; !previous && i-- > 0;)
            if (is_category(list[i]))
                previous = list[i];
        move->parent = previous ? admin_str(previous, "id") : "";
        move->to = beside(from, position(neighbour), false);
    } else {
        move->parent = admin_str(neighbour, "id");
        move->to = beside(from, position(neighbour), true);
    }
    return true;
}
/* The end of a category, or of the channels of no category when target is NULL. */
static bool into(const channel_view *view, size_t index, const json_t *target, channel_move *move)
{
    const json_t *const *list = view->list;
    const json_t *channel = list[index], *last = target;
    if (is_category(channel))
        return false;
    size_t first = 0;
    while (target && first < view->count && list[first] != target)
        ++first;
    if (target && first == view->count)
        return false;
    for (size_t i = target ? first + 1 : 0; i < view->count && !is_category(list[i]); ++i)
        if (list[i] != channel)
            last = list[i];
    move->parent = target ? admin_str(target, "id") : "";
    /* With nothing outside a category yet, the place is before the first one. */
    move->to = last ? beside(position(channel), position(last), true)
                    : beside(position(channel), position(list[0]), false);
    return true;
}
/* The categories of a view in list order. */
static size_t categories(const channel_view *view, const json_t **out)
{
    size_t found = 0;
    for (size_t i = 0; i < view->count; ++i)
        if (is_category(view->list[i]))
            out[found++] = view->list[i];
    return found;
}
/* Takes a move as the draft of the selected channel. A move that would leave
 * the list as the server has it is no draft: the channel is back in its place. */
static void draft(server_settings *s, const channel_move *move)
{
    s->move_to = move->to;
    s->move_category = move->parent != NULL;
    snprintf(s->move_parent, sizeof(s->move_parent), "%s", move->parent ? move->parent : "");
    s->move_after = false;
    channel_view server, drafted;
    view_open(s, &server, false);
    view_open(s, &drafted, true);
    bool same = server.count == drafted.count;
    for (size_t i = 0; same && i < server.count; ++i)
        same = !strcmp(admin_str(server.list[i], "id"), admin_str(drafted.list[i], "id"));
    view_close(&drafted);
    view_close(&server);
    if (same)
        s->move_to = 0;
    else
        s->dirty = true;
}
static int type_index(const char *type)
{
    return !strcmp(type, "voice") ? 1 : !strcmp(type, "category") ? 2 : 0;
}
static void rows(server_settings *s, GArray *out)
{
    admin_row_add(out, ROW_NEW, _("+ Novo canal"), "", 0, true);
    channel_view view;
    view_open(s, &view, true);
    for (size_t i = 0; i < view.count; ++i) {
        char label[256];
        int type = type_index(admin_str(view.list[i], "type"));
        snprintf(label, sizeof(label), "%s%s",
                 type == 2   ? "── "
                 : type == 1 ? "♪ "
                             : "# ",
                 admin_str(view.list[i], "name"));
        admin_row_add(out, admin_str(view.list[i], "id"), label, "", 0, false);
    }
    view_close(&view);
}
static void fill(server_settings *s)
{
    const json_t *channel = selected_channel(s);
    admin_set_text(&s->name, channel ? admin_str(channel, "name") : "");
    admin_set_text(&s->aux, channel ? admin_str(channel, "topic") : "");
    s->name_first = s->aux_first = 0;
    s->choice = channel ? type_index(admin_str(channel, "type")) : 0;
    s->choice2 = 0;
    s->move_to = 0;
    s->move_after = false;
}
/* Whether typed is still the server's text. A field shows the server's text as
 * the input keeps it, without the characters a terminal must never get, so the
 * comparison is with that: text nobody edited is not a change to send. */
static bool untouched(const char *server, const char *typed)
{
    static text_buffer shown;
    static char kept[TEXT_UTF8_BYTES];
    admin_set_text(&shown, server);
    return admin_text(&shown, kept) && !strcmp(kept, typed);
}
/* Whether the form holds something its save would send. */
static bool unsaved(server_settings *s, const json_t *channel)
{
    static char name[TEXT_UTF8_BYTES], topic[TEXT_UTF8_BYTES];
    if (!admin_text(&s->name, name) || !admin_text(&s->aux, topic))
        return true;
    if (!channel)
        return *name || (s->choice != 2 && *topic);
    return s->move_to || !untouched(admin_str(channel, "name"), name) ||
           (s->choice != 2 && !untouched(admin_str(channel, "topic"), topic));
}
/* Roles that have no entry in this channel yet, in catalog order. */
static size_t unlinked(server_settings *s, const json_t *channel, const json_t **out,
                       size_t capacity)
{
    const json_t *roles[4096];
    size_t count = admin_role_list(s, roles, G_N_ELEMENTS(roles)), found = 0;
    const json_t *entries = json_object_get(channel, "permissions");
    for (size_t i = 0; i < count && found < capacity; ++i) {
        bool linked = false;
        size_t j;
        json_t *entry;
        json_array_foreach(entries, j, entry) if (!strcmp(admin_str(entry, "role_id"),
                                                          admin_str(roles[i], "id"))) linked = true;
        if (!linked)
            out[found++] = roles[i];
    }
    return found;
}
static void fields(server_settings *s, GArray *out)
{
    if (!server_admin_channels(s->model)) {
        admin_note(out, _("Carregando canais…"));
        return;
    }
    const json_t *channel = selected_channel(s);
    admin_field_add(out, FIELD_HEADING, 0, channel ? _("Editar canal") : _("Novo canal"));
    admin_field *f = admin_field_add(out, FIELD_TEXT, NAME, _("Nome"));
    f->text = &s->name;
    f->first = &s->name_first;
    if (channel) {
        f = admin_field_add(out, FIELD_INFO, 0, _("Tipo"));
        snprintf(f->value, sizeof(f->value), "%s", _(type_labels[s->choice]));
    } else {
        f = admin_field_add(out, FIELD_CHOICE, TYPE, _("Tipo"));
        snprintf(f->value, sizeof(f->value), "%s", _(type_labels[s->choice]));
    }
    if (s->choice != 2) {
        f = admin_field_add(out, FIELD_AREA, TOPIC, _("Tópico"));
        f->text = &s->aux;
        f->max = ADMIN_TOPIC_MAX;
        f->emoji = true;
    }
    if (channel) {
        /* The place and the category are part of what the save sends. */
        channel_view view;
        view_open(s, &view, true);
        size_t index = view_find(&view, s->selected);
        channel_move move;
        if (index != SIZE_MAX && step(&view, index, true, &move))
            admin_field_add(out, FIELD_BUTTON, UP, _("Mover para cima"));
        if (index != SIZE_MAX && step(&view, index, false, &move))
            admin_field_add(out, FIELD_BUTTON, DOWN, _("Mover para baixo"));
        const json_t *all[CHANNEL_MAX];
        if (index != SIZE_MAX && s->choice != 2 && categories(&view, all)) {
            const json_t *own = channel_order_category(view.list, view.count, index);
            f = admin_field_add(out, FIELD_CHOICE, CATEGORY, _("Categoria"));
            snprintf(f->value, sizeof(f->value), "%s",
                     own ? admin_str(own, "name") : _("Sem categoria"));
        }
        view_close(&view);
    }
    f = admin_field_add(out, FIELD_BUTTON, SAVE, channel ? _("Salvar canal") : _("Criar canal"));
    f->pending = unsaved(s, channel);
    if (!channel)
        return;
    f = admin_field_add(out, FIELD_BUTTON, DELETE_ITEM, _("Excluir canal"));
    f->destructive = true;
    snprintf(f->key, sizeof(f->key), "%s", s->selected);
    admin_field_add(out, FIELD_HEADING, 0, _("Permissões por cargo"));
    admin_note(out, _("Cada caixa é salva no servidor ao ser marcada."));
    size_t i;
    json_t *entry;
    json_array_foreach(json_object_get(channel, "permissions"), i, entry)
    {
        const char *role = admin_str(entry, "role_id");
        const json_t *info = json_object_get(server_admin_roles(s->model), role);
        admin_field_add(out, FIELD_HEADING, 0,
                        *admin_str(info, "name")         ? admin_str(info, "name")
                        : *admin_str(entry, "role_name") ? admin_str(entry, "role_name")
                                                         : _("Cargo"));
        const json_t *flags = json_object_get(entry, "permissions");
        for (int k = 0; k < PERMISSION_CHANNEL_COUNT; ++k) {
            f = admin_field_add(out, FIELD_CHECK, PERMISSION, _(flag_labels[k]));
            f->arg = k;
            f->checked = json_is_true(json_object_get(flags, flag_keys[k]));
            snprintf(f->key, sizeof(f->key), "%s", role);
        }
        f = admin_field_add(out, FIELD_BUTTON, UNLINK, _("Remover vínculo"));
        f->destructive = true;
        snprintf(f->key, sizeof(f->key), "%s", role);
    }
    const json_t *candidates[4096];
    size_t count = unlinked(s, channel, candidates, G_N_ELEMENTS(candidates));
    if (!count)
        return;
    s->choice2 = (s->choice2 % (int)count + (int)count) % (int)count;
    f = admin_field_add(out, FIELD_CHOICE, ADD_ROLE, _("Novo vínculo"));
    snprintf(f->value, sizeof(f->value), "%s", admin_str(candidates[s->choice2], "name"));
    f = admin_field_add(out, FIELD_BUTTON, LINK, _("Vincular cargo"));
    snprintf(f->key, sizeof(f->key), "%s", admin_str(candidates[s->choice2], "id"));
}
static bool send_move(server_settings *s, const json_t *channel)
{
    bool queued = server_admin_channel_move(s->model, s->selected, position(channel), s->move_to,
                                            s->move_category ? s->move_parent : NULL);
    if (!queued)
        admin_error(s, _("Não foi possível mover o canal agora."));
    return queued;
}
static void save(server_settings *s)
{
    static char name[TEXT_UTF8_BYTES], topic[TEXT_UTF8_BYTES];
    if (!admin_text(&s->name, name) || !admin_text(&s->aux, topic)) {
        admin_error(s, _("Texto inválido."));
        return;
    }
    const json_t *channel = selected_channel(s);
    /* A category has no topic. A topic nobody edited is neither checked nor
     * sent: the server may hold one this form would not accept. */
    bool same = s->choice == 2 || (channel && untouched(admin_str(channel, "topic"), topic));
    if (!admin_check_field(s, NAME, _("Nome"), name, 0, true))
        return;
    const char *problem = same ? NULL : server_admin_check_topic(topic);
    if (problem) {
        admin_invalid(s, TOPIC, problem);
        return;
    }
    bool queued;
    if (channel) {
        bool text = !same || !untouched(admin_str(channel, "name"), name);
        bool move = s->move_to != 0;
        if (!text && !move) {
            snprintf(s->feedback, sizeof(s->feedback), "%s", _("Nenhuma alteração para salvar."));
            return;
        }
        /* One request at a time: the name and topic first, then the move, which
         * sent() sends when the server confirms them. */
        if (text) {
            queued = server_admin_channel_save(s->model, s->selected, name, same ? NULL : topic);
            s->move_after = queued && move;
        } else {
            /* The move goes now: a save refused before it must not send it again
             * once this one is confirmed. */
            s->move_after = false;
            queued = send_move(s, channel);
        }
    } else
        queued = server_admin_channel_create(s->model, name, types[s->choice],
                                             s->choice == 2 ? NULL : topic);
    if (queued)
        admin_sent(s);
}
/* The server confirmed what the save sent: the move, when one waited for the
 * name and topic, goes now. */
static bool sent(server_settings *s)
{
    const json_t *channel = selected_channel(s);
    bool follows = s->move_after;
    s->move_after = false;
    return follows && channel && s->move_to && send_move(s, channel);
}
static void reorder(server_settings *s, bool up)
{
    channel_view view;
    view_open(s, &view, true);
    size_t index = view_find(&view, s->selected);
    channel_move move;
    if (index != SIZE_MAX && step(&view, index, up, &move))
        draft(s, &move);
    view_close(&view);
}
/* The next category, or the one before, as where the save will put the channel:
 * none, then each category in list order. */
static void recategorize(server_settings *s, int direction)
{
    channel_view view;
    view_open(s, &view, true);
    size_t index = view_find(&view, s->selected);
    const json_t *all[CHANNEL_MAX];
    size_t found = index == SIZE_MAX ? 0 : categories(&view, all), choice = 0;
    const json_t *own = found ? channel_order_category(view.list, view.count, index) : NULL;
    for (size_t i = 0; own && i < found; ++i)
        if (all[i] == own)
            choice = i + 1;
    choice = (choice + (direction < 0 ? found : 1)) % (found + 1);
    channel_move move;
    if (found && into(&view, index, choice ? all[choice - 1] : NULL, &move))
        draft(s, &move);
    view_close(&view);
}
static void toggle(server_settings *s, const admin_field *f)
{
    const json_t *channel = selected_channel(s);
    size_t i;
    json_t *entry;
    json_array_foreach(json_object_get(channel, "permissions"), i, entry)
    {
        if (strcmp(admin_str(entry, "role_id"), f->key))
            continue;
        bool flags[PERMISSION_CHANNEL_COUNT];
        const json_t *current = json_object_get(entry, "permissions");
        for (int k = 0; k < PERMISSION_CHANNEL_COUNT; ++k)
            flags[k] = json_is_true(json_object_get(current, flag_keys[k]));
        flags[f->arg] = !flags[f->arg];
        server_admin_channel_role(s->model, s->selected, f->key, flags);
        return;
    }
}
static void activate(server_settings *s, const admin_field *f, int direction)
{
    if (f->id == TYPE) {
        s->choice = (s->choice + (direction < 0 ? 2 : 1)) % 3;
        s->dirty = true;
    } else if (f->id == ADD_ROLE) {
        s->choice2 += direction < 0 ? -1 : 1;
    } else if (f->id == SAVE)
        save(s);
    else if (f->id == UP || f->id == DOWN)
        reorder(s, f->id == UP);
    else if (f->id == CATEGORY)
        recategorize(s, direction);
    else if (f->id == DELETE_ITEM && admin_confirmed(s, f)) {
        if (server_admin_channel_delete(s->model, f->key))
            admin_select(s, ROW_NEW);
    } else if (f->id == PERMISSION && f->arg >= 0 && f->arg < PERMISSION_CHANNEL_COUNT)
        toggle(s, f);
    else if (f->id == UNLINK && admin_confirmed(s, f))
        server_admin_channel_role_remove(s->model, s->selected, f->key);
    else if (f->id == LINK) {
        /* A new entry starts with reading and sending; the boxes adjust it. */
        bool flags[PERMISSION_CHANNEL_COUNT] = {true, true, false, false};
        server_admin_channel_role(s->model, s->selected, f->key, flags);
    }
}
const admin_tab_ops tab_channels = {
    .list = true,
    .empty = N_("Nenhum canal."),
    .rows = rows,
    .fill = fill,
    .fields = fields,
    .activate = activate,
    .submit = save,
    .saves = true,
    .sent = sent,
};
