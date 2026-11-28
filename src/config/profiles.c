#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include "config/profiles.h"
#include "config/hardware_acceleration.h"
#include "config/profiles_storage.h"
#include "model/text/translation.h"
#include "net/auth/client.h"
#include "net/rate_limit.h"
#include "platform/runtime.h"

#include <curl/curl.h>
#include <errno.h>
#include <fcntl.h>
#include <jansson.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CONFIG_BYTES (256U * 1024U)

static bool error(profile_config *config, const char *message)
{
    snprintf(config->message, sizeof(config->message), "%s", message);
    return false;
}

static bool identifier(const char *value)
{
    if (!value || strlen(value) != PROFILE_ID_BYTES - 1)
        return false;
    for (size_t i = 0; value[i]; ++i)
        if (!((value[i] >= '0' && value[i] <= '9') || (value[i] >= 'a' && value[i] <= 'f')))
            return false;
    return true;
}

bool profiles_random_id(char output[PROFILE_ID_BYTES])
{
    unsigned char bytes[16];
    if (!papo_random_bytes(bytes, sizeof(bytes)))
        return false;
    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < sizeof(bytes); ++i) {
        output[2 * i] = hex[bytes[i] >> 4];
        output[2 * i + 1] = hex[bytes[i] & 15];
    }
    output[32] = 0;
    return true;
}

static bool profile_name(const char *input, char output[PROFILE_NAME_BYTES])
{
    if (!input)
        return false;
    while (*input == ' ')
        ++input;
    size_t length = strlen(input);
    while (length && input[length - 1] == ' ')
        --length;
    if (!length || length >= PROFILE_NAME_BYTES)
        return false;
    for (size_t i = 0; i < length; ++i) {
        unsigned char value = (unsigned char)input[i];
        if (value < 32 || value == 127 ||
            (value == 0xc2 && i + 1 < length && (unsigned char)input[i + 1] >= 0x80 &&
             (unsigned char)input[i + 1] <= 0x9f))
            return false;
    }
    memcpy(output, input, length);
    output[length] = '\0';
    json_t *check = json_string(output); /* Jansson validates UTF-8. */
    if (!check)
        return false;
    json_decref(check);
    return true;
}

static bool profile_url(profile_config *config, const char *input, bool allow_http,
                        char output[PROFILE_URL_BYTES])
{
    char reason[192];
    char *normalized = auth_normalize_url(input, reason, sizeof(reason));
    if (!normalized)
        return error(config, reason);
    bool result = true;
    if (strlen(normalized) >= PROFILE_URL_BYTES)
        result = error(config, _("URL muito longa; use até 2048 bytes UTF-8."));
    else if (!allow_http && strncmp(normalized, "http://", 7) == 0)
        result =
            error(config, _("HTTP local exige iniciar com --allow-local-http. Prefira HTTPS."));
    else
        snprintf(output, PROFILE_URL_BYTES, "%s", normalized);
    curl_free(normalized);
    return result;
}

const server_profile *profiles_find(const profile_config *config, const char *id)
{
    if (!config || !id)
        return NULL;
    for (size_t i = 0; i < config->count; ++i)
        if (strcmp(config->profiles[i].id, id) == 0)
            return &config->profiles[i];
    return NULL;
}

static const char *json_text(json_t *value, size_t limit)
{
    if (!json_is_string(value))
        return NULL;
    const char *text = json_string_value(value);
    size_t length = json_string_length(value);
    return length < limit && strlen(text) == length ? text : NULL;
}

/* The format of a file left by a later version of the program; 0 for any other content. */
static json_int_t newer_format(const json_t *root)
{
    json_t *version = json_is_object(root) ? json_object_get(root, "version") : NULL;
    return json_is_integer(version) && json_integer_value(version) > PROFILE_FILE_VERSION
               ? json_integer_value(version)
               : 0;
}

static bool screen_share_valid(int height, int framerate)
{
    return (height == 720 || height == 1080) &&
           (framerate == 5 || framerate == 15 || framerate == 30);
}
static bool decode(profile_config *config, json_t *root)
{
    config->mode = APP_MODE_NORMAL;
    config->language = LANGUAGE_SYSTEM;
    config->player_volume = PLAYER_VOLUME_DEFAULT;
    audio_config_default(&config->audio);
    accessibility_default(&config->accessibility);
    config->screen_share =
        (screen_share_config){.height = 1080, .framerate = 15, .cursor = true, .audio = true};
    config->hardware_acceleration = true;
    if (!json_is_object(root) || !json_is_integer(json_object_get(root, "version")))
        return false;
    json_int_t version = json_integer_value(json_object_get(root, "version"));
    if (version == 1) {
        if (json_object_size(root) != 3)
            return false;
    } else if (version >= 2 && version <= PROFILE_FILE_VERSION) {
        json_t *rate = json_object_get(root, "requests_per_second");
        json_t *burst = json_object_get(root, "request_burst");
        if (json_object_size(root) != (version == 2    ? 5U
                                       : version == 3  ? 7U
                                       : version == 4  ? 8U
                                       : version == 5  ? 9U
                                       : version == 6  ? 10U
                                       : version == 7  ? 11U
                                       : version == 8  ? 12U
                                       : version == 9  ? 13U
                                       : version == 10 ? 14U
                                       : version <= 13 ? 15U
                                       : version == 14 ? 16U
                                       : version == 15 ? 17U
                                       : version == 16 ? 18U
                                                       : 19U) ||
            !json_is_number(rate) || !json_is_integer(burst) || json_integer_value(burst) <= 0 ||
            json_integer_value(burst) > UINT_MAX ||
            !net_rate_parameters_valid(json_number_value(rate),
                                       (unsigned)json_integer_value(burst)))
            return false;
        config->requests_per_second = json_number_value(rate);
        config->request_burst = (unsigned)json_integer_value(burst);
        if (version >= 3) {
            json_t *desktop = json_object_get(root, "desktop_notifications"),
                   *preview = json_object_get(root, "notification_preview");
            if (!json_is_boolean(desktop) || !json_is_boolean(preview))
                return false;
            config->desktop_notifications = json_is_true(desktop);
            config->notification_preview = json_is_true(preview);
        }
    } else
        return false;
    if (version >= 4 &&
        !app_mode_parse(json_text(json_object_get(root, "app_mode"), 16), &config->mode))
        return false;
    if (version >= 5) {
        json_t *group = json_object_get(root, "members_by_status");
        if (!json_is_boolean(group))
            return false;
        config->members_by_status = json_is_true(group);
    }
    if (version >= 6) {
        json_t *volume = json_object_get(root, "player_volume");
        if (!json_is_integer(volume) || json_integer_value(volume) < PLAYER_VOLUME_MIN ||
            json_integer_value(volume) > PLAYER_VOLUME_MAX)
            return false;
        config->player_volume = (int)json_integer_value(volume);
    }
    if (version >= 7 && !audio_config_decode(&config->audio, json_object_get(root, "audio")))
        return false;
    if (version >= 8) {
        json_t *sounds = json_object_get(root, "notification_sounds");
        if (!json_is_boolean(sounds))
            return false;
        config->notification_sounds = json_is_true(sounds);
    }
    if (version >= 9 &&
        !language_choice_parse(json_text(json_object_get(root, "language"), 8), &config->language))
        return false;
    if (version >= 10 &&
        !keymap_overrides_decode(&config->shortcuts, json_object_get(root, "shortcuts")))
        return false;
    if (version >= 11 &&
        !accessibility_decode(&config->accessibility, json_object_get(root, "accessibility"),
                              (int)version))
        return false;
    if (version >= 14) {
        json_t *update = json_object_get(root, "update_check");
        if (!json_is_boolean(update))
            return false;
        config->update_check = json_is_true(update);
    }
    if (version >= 15) {
        json_t *prereleases = json_object_get(root, "update_prereleases");
        if (!json_is_boolean(prereleases))
            return false;
        config->update_prereleases = json_is_true(prereleases);
    }
    if (version >= 16) {
        json_t *share = json_object_get(root, "screen_share"),
               *height = json_object_get(share, "height"),
               *framerate = json_object_get(share, "framerate"),
               *cursor = json_object_get(share, "cursor");
        /* Format 18 added the computer's sound; earlier files send it, as it is by default. */
        json_t *audio = json_object_get(share, "audio");
        if (!json_is_object(share) || json_object_size(share) != (version >= 18 ? 4U : 3U) ||
            !json_is_integer(height) || !json_is_integer(framerate) || !json_is_boolean(cursor) ||
            (version >= 18 && !json_is_boolean(audio)) || json_integer_value(height) > 1080 ||
            json_integer_value(framerate) > 30 ||
            !screen_share_valid((int)json_integer_value(height),
                                (int)json_integer_value(framerate)))
            return false;
        config->screen_share =
            (screen_share_config){.height = (int)json_integer_value(height),
                                  .framerate = (int)json_integer_value(framerate),
                                  .cursor = json_is_true(cursor),
                                  .audio = version >= 18 ? json_is_true(audio) : true};
    }
    if (version >= 17) {
        json_t *hardware = json_object_get(root, "hardware_acceleration");
        if (!json_is_boolean(hardware))
            return false;
        config->hardware_acceleration = json_is_true(hardware);
    }
    json_t *array = json_object_get(root, "profiles");
    json_t *selected = json_object_get(root, "selected_profile");
    if (!json_is_array(array) || json_array_size(array) > PROFILE_LIMIT)
        return false;
    for (size_t i = 0; i < json_array_size(array); ++i) {
        json_t *item = json_array_get(array, i);
        const char *id = json_text(json_object_get(item, "id"), PROFILE_ID_BYTES);
        const char *name = json_text(json_object_get(item, "name"), PROFILE_NAME_BYTES);
        const char *url = json_text(json_object_get(item, "url"), PROFILE_URL_BYTES);
        if (!json_is_object(item) || json_object_size(item) != 3 || !identifier(id) ||
            profiles_find(config, id))
            return false;
        server_profile *profile = &config->profiles[config->count];
        if (!profile_name(name, profile->name) || !profile_url(config, url, true, profile->url))
            return false;
        snprintf(profile->id, sizeof(profile->id), "%s", id);
        ++config->count;
    }
    if (!json_is_null(selected)) {
        const char *id = json_text(selected, PROFILE_ID_BYTES);
        if (!profiles_find(config, id))
            return false;
        snprintf(config->selected, sizeof(config->selected), "%s", id);
    }
    return true;
}

bool profiles_reload(profile_config *config)
{
    profiles_storage_close(config);
    memset(config, 0, sizeof(*config));
    config->directory = -1;
    config->requests_per_second = PAPO_REQUESTS_PER_SECOND;
    config->request_burst = PAPO_REQUEST_BURST;
    config->desktop_notifications = config->notification_preview = config->notification_sounds =
        true;
    config->update_check = true;
    audio_config_default(&config->audio);
    accessibility_default(&config->accessibility);
    config->screen_share =
        (screen_share_config){.height = 1080, .framerate = 15, .cursor = true, .audio = true};
    config->hardware_acceleration = true;
    hardware_acceleration_set(true);
    config->player_volume = PLAYER_VOLUME_DEFAULT;
    player_volume_set(PLAYER_VOLUME_DEFAULT);
    if (!profiles_storage_open(config)) {
        config->file_state = PROFILE_FILE_NO_DIRECTORY;
        return false;
    }
    char *buffer = NULL;
    size_t length = 0;
    int loaded = profiles_storage_read(config, &buffer, &length);
    if (loaded < 0) {
        config->file_state = PROFILE_FILE_UNREADABLE;
        return error(config, K_("Configuração inacessível; o arquivo foi preservado. Corrija-o e "
                                "use {k1:app.refresh}."));
    }
    if (!loaded) {
        config->writable = true;
        net_rate_configure(config->requests_per_second, config->request_burst);
        snprintf(config->message, sizeof(config->message), _("Adicione um servidor para começar."));
        return true;
    }
    bool valid = true;
    json_error_t diagnostic;
    json_t *root = valid ? json_loadb(buffer, length, JSON_REJECT_DUPLICATES, &diagnostic) : NULL;
    free(buffer);
    /* A later format is told apart from damage: its file is sound, only unknown here. */
    json_int_t newer = newer_format(root);
    valid = root && !newer && decode(config, root);
    json_decref(root);
    if (!valid) {
        memset(config->profiles, 0, sizeof(config->profiles));
        config->count = 0;
        config->selected[0] = '\0';
        config->requests_per_second = PAPO_REQUESTS_PER_SECOND;
        config->request_burst = PAPO_REQUEST_BURST;
        config->desktop_notifications = config->notification_preview = config->notification_sounds =
            true;
        audio_config_default(&config->audio);
        memset(&config->shortcuts, 0, sizeof(config->shortcuts));
        accessibility_default(&config->accessibility);
        config->hardware_acceleration = true;
        config->player_volume = PLAYER_VOLUME_DEFAULT;
        player_volume_set(PLAYER_VOLUME_DEFAULT);
        if (newer) {
            config->file_state = PROFILE_FILE_NEWER;
            config->file_version = newer > INT_MAX ? INT_MAX : (int)newer;
            snprintf(config->message, sizeof(config->message),
                     _("Configuração de uma versão mais nova do Papo TUI (formato %d; esta lê "
                       "até o %d). Arquivo preservado."),
                     config->file_version, PROFILE_FILE_VERSION);
            return false;
        }
        config->file_state = PROFILE_FILE_INVALID;
        return error(config, K_("Configuração inválida ou incompatível; arquivo preservado. "
                                "Corrija-o e use {k1:app.refresh}."));
    }
    config->writable = config->existed = true;
    player_volume_set(config->player_volume);
    hardware_acceleration_set(config->hardware_acceleration);
    if (!net_rate_configure(config->requests_per_second, config->request_burst))
        return error(
            config,
            _("Perfis carregados; falha no relógio impediu aplicar os limites nesta sessão."));
    snprintf(config->message, sizeof(config->message),
             _("Perfis carregados; senhas e cookies não são salvos."));
    return true;
}

bool profiles_path(const profile_config *config, char *output, size_t size)
{
    if (!size)
        return false;
    if (config && profiles_storage_path(config, output, size))
        return true;
    output[0] = '\0';
    return false;
}

profile_config *profiles_create(void)
{
    profile_config *config = calloc(1, sizeof(*config));
    if (!config)
        return NULL;
    config->directory = -1;
    profiles_reload(config);
    return config;
}

void profiles_destroy(profile_config *config)
{
    if (!config)
        return;
    profiles_storage_close(config);
    free(config);
}

static bool save_locked(profile_config *config)
{
    json_t *array = json_array();
    if (!array)
        return error(config, _("Memória insuficiente para salvar os perfis."));
    for (size_t i = 0; i < config->count; ++i) {
        const server_profile *profile = &config->profiles[i];
        json_t *item = json_pack("{s:s,s:s,s:s}", "id", profile->id, "name", profile->name, "url",
                                 profile->url);
        if (!item || json_array_append_new(array, item) < 0) {
            json_decref(array);
            return error(config, _("Memória insuficiente para salvar os perfis."));
        }
    }
    json_t *selection = *config->selected ? json_string(config->selected) : json_null();
    json_t *root =
        selection
            ? json_pack("{s:i,s:O,s:O,s:f,s:I,s:b,s:b,s:b,s:s,s:s,s:b,s:i,s:b,s:b,s:b}", "version",
                        PROFILE_FILE_VERSION, "profiles", array, "selected_profile", selection,
                        "requests_per_second", config->requests_per_second, "request_burst",
                        (json_int_t)config->request_burst, "desktop_notifications",
                        config->desktop_notifications, "notification_preview",
                        config->notification_preview, "notification_sounds",
                        config->notification_sounds, "app_mode", app_mode_name(config->mode),
                        "language", language_choice_name(config->language), "members_by_status",
                        config->members_by_status, "player_volume",
                        (json_int_t)config->player_volume, "update_check", config->update_check,
                        "update_prereleases", config->update_prereleases, "hardware_acceleration",
                        config->hardware_acceleration)
            : NULL;
    json_decref(selection);
    json_decref(array);
    json_t *audio = audio_config_encode(&config->audio);
    json_t *shortcuts = keymap_overrides_encode(&config->shortcuts);
    json_t *accessibility = accessibility_encode(&config->accessibility);
    json_t *share = json_pack("{s:i,s:i,s:b,s:b}", "height", config->screen_share.height,
                              "framerate", config->screen_share.framerate, "cursor",
                              config->screen_share.cursor, "audio", config->screen_share.audio);
    if (!root || !audio || !shortcuts || !accessibility || !share ||
        json_object_set(root, "screen_share", share) < 0 ||
        json_object_set(root, "audio", audio) < 0 ||
        json_object_set(root, "shortcuts", shortcuts) < 0 ||
        json_object_set(root, "accessibility", accessibility) < 0) {
        json_decref(root);
        root = NULL;
    }
    json_decref(audio);
    json_decref(shortcuts);
    json_decref(accessibility);
    json_decref(share);
    char *serialized = root ? json_dumps(root, JSON_INDENT(2) | JSON_SORT_KEYS) : NULL;
    json_decref(root);
    if (!serialized)
        return error(config, _("Memória insuficiente para salvar os perfis."));
    if (strlen(serialized) > CONFIG_BYTES) {
        free(serialized);
        return error(config, _("A configuração ultrapassou o limite de 256 KiB."));
    }
    bool result = profiles_storage_commit(config, serialized);
    free(serialized);
    return result;
}

static bool save(profile_config *config)
{
    return profiles_storage_save(config, save_locked);
}

static profile_config *candidate(profile_config *config)
{
    if (!config->writable && config->file_state == PROFILE_FILE_NEWER) {
        error(config, _("Configuração bloqueada: arquivo de uma versão mais nova do Papo TUI."));
        return NULL;
    }
    if (!config->writable) {
        error(config, K_("Configuração bloqueada; corrija o arquivo e use {k1:app.refresh}. Nenhum "
                         "perfil foi "
                         "alterado."));
        return NULL;
    }
    profile_config *copy = malloc(sizeof(*copy));
    if (!copy) {
        error(config, _("Memória insuficiente para alterar os perfis."));
        return NULL;
    }
    *copy = *config;
    return copy;
}

static bool commit(profile_config *config, profile_config *copy)
{
    bool result = save(copy);
    if (result)
        *config = *copy;
    else
        snprintf(config->message, sizeof(config->message), "%s", copy->message);
    free(copy); /* Descriptor is shared with config, never owned by this copy. */
    return result;
}

bool profiles_update(profile_config *config, const char *id, const char *name, const char *url,
                     bool allow_local_http, char output_id[PROFILE_ID_BYTES])
{
    config->invalid_field = 0;
    profile_config *copy = candidate(config);
    if (!copy)
        return false;
    size_t index = copy->count;
    if (id && *id) {
        const server_profile *found = profiles_find(copy, id);
        if (!found) {
            free(copy);
            return error(config, K_("Perfil não encontrado. Use {k1:app.refresh}."));
        }
        index = (size_t)(found - copy->profiles);
    } else if (index >= PROFILE_LIMIT) {
        free(copy);
        return error(config, _("Limite de 64 perfis atingido."));
    }
    server_profile *profile = &copy->profiles[index];
    if (!profile_name(name, profile->name)) {
        free(copy);
        config->invalid_field = 1;
        return error(config, _("Informe um nome sem controles, com até 128 bytes UTF-8."));
    }
    if (!profile_url(config, url, allow_local_http, profile->url)) {
        free(copy);
        config->invalid_field = 2;
        return false;
    }
    if (index == copy->count) {
        do {
            if (!profiles_random_id(profile->id)) {
                free(copy);
                return error(config, _("Não foi possível gerar o ID do perfil."));
            }
        } while (profiles_find(copy, profile->id));
        ++copy->count;
    }
    char saved_id[PROFILE_ID_BYTES];
    snprintf(saved_id, sizeof(saved_id), "%s", profile->id);
    bool result = commit(config, copy);
    if (result && output_id)
        snprintf(output_id, PROFILE_ID_BYTES, "%s", saved_id);
    return result;
}

bool profiles_remove(profile_config *config, const char *id)
{
    const server_profile *found = profiles_find(config, id);
    if (!found)
        return error(config, _("Perfil não encontrado."));
    size_t index = (size_t)(found - config->profiles);
    profile_config *copy = candidate(config);
    if (!copy)
        return false;
    if (strcmp(copy->selected, id) == 0)
        copy->selected[0] = '\0';
    memmove(copy->profiles + index, copy->profiles + index + 1,
            (copy->count - index - 1) * sizeof(copy->profiles[0]));
    memset(copy->profiles + --copy->count, 0, sizeof(copy->profiles[0]));
    return commit(config, copy);
}

bool profiles_select(profile_config *config, const char *id, bool allow_local_http)
{
    const server_profile *found = profiles_find(config, id);
    if (!found)
        return error(config, _("Perfil não encontrado."));
    char url[PROFILE_URL_BYTES];
    if (!profile_url(config, found->url, allow_local_http, url))
        return false;
    profile_config *copy = candidate(config);
    if (!copy)
        return false;
    snprintf(copy->selected, sizeof(copy->selected), "%s", id);
    return commit(config, copy);
}

bool profiles_set_rate(profile_config *config, double requests_per_second, unsigned burst)
{
    if (!net_rate_parameters_valid(requests_per_second, burst))
        return error(config, _("Use uma taxa positiva e finita e um burst inteiro positivo."));
    profile_config *copy = candidate(config);
    if (!copy)
        return false;
    copy->requests_per_second = requests_per_second;
    copy->request_burst = burst;
    if (!commit(config, copy))
        return false;
    if (!net_rate_configure(requests_per_second, burst))
        snprintf(config->message, sizeof(config->message),
                 _("Limites salvos; falha no relógio impediu aplicá-los nesta sessão."));
    /* The storage notices start with this text in every language (see po/en.po). */
    else if (strncmp(config->message, _("Perfis salvos;"), strlen(_("Perfis salvos;"))) == 0)
        snprintf(config->message, sizeof(config->message),
                 _("Limites salvos: %.8g req/s · burst %u."), requests_per_second, burst);
    return true;
}
bool profiles_set_notifications(profile_config *config, bool desktop, bool preview)
{
    profile_config *copy = candidate(config);
    if (!copy)
        return false;
    copy->desktop_notifications = desktop;
    copy->notification_preview = preview;
    return commit(config, copy);
}
bool profiles_set_sounds(profile_config *config, bool sounds)
{
    profile_config *copy = candidate(config);
    if (!copy)
        return false;
    copy->notification_sounds = sounds;
    return commit(config, copy);
}
bool profiles_set_update_check(profile_config *config, bool automatic)
{
    profile_config *copy = candidate(config);
    if (!copy)
        return false;
    copy->update_check = automatic;
    return commit(config, copy);
}
bool profiles_set_screen_share(profile_config *config, int height, int framerate, bool cursor,
                               bool audio)
{
    if (!screen_share_valid(height, framerate))
        return error(config, _("Opção de compartilhamento de tela inválida."));
    profile_config *copy = candidate(config);
    if (!copy)
        return false;
    copy->screen_share = (screen_share_config){
        .height = height, .framerate = framerate, .cursor = cursor, .audio = audio};
    return commit(config, copy);
}
bool profiles_set_update_prereleases(profile_config *config, bool accepted)
{
    profile_config *copy = candidate(config);
    if (!copy)
        return false;
    copy->update_prereleases = accepted;
    return commit(config, copy);
}

bool profiles_set_mode(profile_config *config, app_mode mode)
{
    if (mode < APP_MODE_NORMAL || mode > APP_MODE_ULTRALIGHT)
        return error(config, _("Modo inválido."));
    profile_config *copy = candidate(config);
    if (!copy)
        return false;
    copy->mode = mode;
    return commit(config, copy);
}

bool profiles_set_settings(profile_config *config, app_mode mode, language_choice language,
                           bool hardware_acceleration, const audio_config *audio,
                           const keymap_overrides *shortcuts,
                           const accessibility_config *accessibility)
{
    if (mode < APP_MODE_NORMAL || mode > APP_MODE_ULTRALIGHT || language < LANGUAGE_SYSTEM ||
        language > LANGUAGE_ENGLISH || !audio_config_valid(audio))
        return error(config, _("Configuração de áudio inválida."));
    if (shortcuts && shortcuts->count > KEYMAP_OVERRIDES)
        return error(config, _("Atalhos inválidos."));
    if (accessibility && !accessibility_valid(accessibility))
        return error(config, _("Configuração de acessibilidade inválida."));
    profile_config *copy = candidate(config);
    if (!copy)
        return false;
    copy->mode = mode;
    copy->language = language;
    copy->hardware_acceleration = hardware_acceleration;
    copy->audio = *audio;
    if (shortcuts)
        copy->shortcuts = *shortcuts;
    if (accessibility)
        copy->accessibility = *accessibility;
    if (!commit(config, copy))
        return false;
    hardware_acceleration_set(hardware_acceleration);
    return true;
}

bool profiles_set_shortcuts(profile_config *config, const keymap_overrides *shortcuts)
{
    if (!shortcuts || shortcuts->count > KEYMAP_OVERRIDES)
        return error(config, _("Atalhos inválidos."));
    profile_config *copy = candidate(config);
    if (!copy)
        return false;
    copy->shortcuts = *shortcuts;
    return commit(config, copy);
}

bool profiles_set_member_grouping(profile_config *config, bool by_status)
{
    profile_config *copy = candidate(config);
    if (!copy)
        return false;
    copy->members_by_status = by_status;
    return commit(config, copy);
}
bool profiles_set_player_volume(profile_config *config, int level)
{
    if (level < PLAYER_VOLUME_MIN || level > PLAYER_VOLUME_MAX)
        return error(config, _("Escolha um volume entre 0 e 100."));
    profile_config *copy = candidate(config);
    if (!copy)
        return false;
    copy->player_volume = level;
    if (!commit(config, copy))
        return false;
    player_volume_set(level);
    return true;
}
