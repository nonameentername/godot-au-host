#include "au_host.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace {

struct AuBackendState {
    std::mutex mutex;
    std::string search_path;
};

char *dup_cstr(const std::string &s) {
    char *copy = static_cast<char *>(std::malloc(s.size() + 1));
    if (copy) {
        std::memcpy(copy, s.c_str(), s.size() + 1);
    }
    return copy;
}

// --- Instance vtable wrappers ---

int au_inst_load_plugin(void *user_data, const char *uri) {
    auto *inst = static_cast<au_backend::AuInstance *>(user_data);
    return (inst && uri && inst->load_plugin(uri)) ? 1 : 0;
}

int au_inst_prepare(void *user_data, int32_t max_frames) {
    auto *inst = static_cast<au_backend::AuInstance *>(user_data);
    return (inst && inst->prepare(max_frames)) ? 1 : 0;
}

int au_inst_activate(void *user_data) {
    auto *inst = static_cast<au_backend::AuInstance *>(user_data);
    return (inst && inst->activate()) ? 1 : 0;
}

void au_inst_deactivate(void *user_data) {
    if (auto *inst = static_cast<au_backend::AuInstance *>(user_data)) {
        inst->deactivate();
    }
}

int au_inst_perform(void *user_data, int32_t frames) {
    auto *inst = static_cast<au_backend::AuInstance *>(user_data);
    return inst ? inst->perform(frames) : 0;
}

int32_t au_inst_get_in_ch(void *user_data) {
    auto *inst = static_cast<au_backend::AuInstance *>(user_data);
    return inst ? inst->get_input_channel_count() : 0;
}

int32_t au_inst_get_out_ch(void *user_data) {
    auto *inst = static_cast<au_backend::AuInstance *>(user_data);
    return inst ? inst->get_output_channel_count() : 0;
}

float *au_inst_get_in_buf(void *user_data, int32_t ch) {
    auto *inst = static_cast<au_backend::AuInstance *>(user_data);
    return inst ? inst->get_input_channel_buffer(ch) : nullptr;
}

float *au_inst_get_out_buf(void *user_data, int32_t ch) {
    auto *inst = static_cast<au_backend::AuInstance *>(user_data);
    return inst ? inst->get_output_channel_buffer(ch) : nullptr;
}

int32_t au_inst_get_in_midi(void *user_data) {
    auto *inst = static_cast<au_backend::AuInstance *>(user_data);
    return inst ? inst->get_input_midi_count() : 0;
}

int32_t au_inst_get_out_midi(void *user_data) {
    auto *inst = static_cast<au_backend::AuInstance *>(user_data);
    return inst ? inst->get_output_midi_count() : 0;
}

void au_inst_write_midi_in(void *user_data, int32_t bus, const AudioPluginHostMidiEvent *event) {
    auto *inst = static_cast<au_backend::AuInstance *>(user_data);
    if (inst && event) {
        inst->write_midi_in(bus, *event);
    }
}

int au_inst_read_midi_out(void *user_data, int32_t bus, AudioPluginHostMidiEvent *out_event) {
    auto *inst = static_cast<au_backend::AuInstance *>(user_data);
    return (inst && out_event && inst->read_midi_out(bus, *out_event)) ? 1 : 0;
}

int32_t au_inst_get_in_param_count(void *user_data) {
    auto *inst = static_cast<au_backend::AuInstance *>(user_data);
    return inst ? inst->get_input_parameter_count() : 0;
}

int32_t au_inst_get_out_param_count(void *user_data) {
    auto *inst = static_cast<au_backend::AuInstance *>(user_data);
    return inst ? inst->get_output_parameter_count() : 0;
}

int au_inst_get_in_param_info(void *user_data, int32_t index, AudioPluginHostParamInfo *out_info) {
    auto *inst = static_cast<au_backend::AuInstance *>(user_data);
    return (inst && inst->get_input_parameter_info(index, out_info)) ? 1 : 0;
}

int au_inst_get_out_param_info(void *user_data, int32_t index, AudioPluginHostParamInfo *out_info) {
    auto *inst = static_cast<au_backend::AuInstance *>(user_data);
    return (inst && inst->get_output_parameter_info(index, out_info)) ? 1 : 0;
}

void au_inst_free_param_info(void *, AudioPluginHostParamInfo *info) {
    au_backend::AuInstance::free_parameter_info(info);
}

float au_inst_get_in_param_value(void *user_data, int32_t index) {
    auto *inst = static_cast<au_backend::AuInstance *>(user_data);
    return inst ? inst->get_input_parameter_value(index) : 0.0f;
}

void au_inst_set_in_param_value(void *user_data, int32_t index, float value) {
    if (auto *inst = static_cast<au_backend::AuInstance *>(user_data)) {
        inst->set_input_parameter_value(index, value);
    }
}

float au_inst_get_out_param_value(void *user_data, int32_t index) {
    auto *inst = static_cast<au_backend::AuInstance *>(user_data);
    return inst ? inst->get_output_parameter_value(index) : 0.0f;
}

void au_inst_set_out_param_value(void *user_data, int32_t index, float value) {
    if (auto *inst = static_cast<au_backend::AuInstance *>(user_data)) {
        inst->set_output_parameter_value(index, value);
    }
}

int au_inst_get_presets(void *user_data, AudioPluginHostStringList *out_presets) {
    auto *inst = static_cast<au_backend::AuInstance *>(user_data);
    if (!inst || !out_presets) {
        return 0;
    }
    const auto presets = inst->get_presets();
    out_presets->count = presets.size();
    out_presets->items = nullptr;
    if (!presets.empty()) {
        out_presets->items = static_cast<const char **>(std::calloc(presets.size(), sizeof(const char *)));
        if (!out_presets->items) {
            out_presets->count = 0;
            return 0;
        }
        for (size_t i = 0; i < presets.size(); ++i) {
            out_presets->items[i] = dup_cstr(presets[i]);
        }
    }
    return 1;
}

void au_inst_free_string_list(void *, AudioPluginHostStringList *list) {
    if (!list || !list->items) {
        return;
    }
    for (size_t i = 0; i < list->count; ++i) {
        std::free(const_cast<char *>(list->items[i]));
    }
    std::free(list->items);
    list->items = nullptr;
    list->count = 0;
}

int au_inst_load_preset(void *user_data, const char *preset) {
    auto *inst = static_cast<au_backend::AuInstance *>(user_data);
    return (inst && preset && inst->load_preset(preset)) ? 1 : 0;
}

void au_inst_dump_info(void *user_data) {
    if (auto *inst = static_cast<au_backend::AuInstance *>(user_data)) {
        inst->dump_info();
    }
}

void au_inst_destroy(void *user_data) {
    delete static_cast<au_backend::AuInstance *>(user_data);
}

int au_inst_get_state(void *user_data, AudioPluginHostBlob *out_state) {
    auto *inst = static_cast<au_backend::AuInstance *>(user_data);
    if (!inst || !out_state) {
        return 0;
    }
    out_state->data = nullptr;
    out_state->size = 0;

    std::vector<uint8_t> bytes;
    if (!inst->get_state(bytes)) {
        return 0;
    }
    if (!bytes.empty()) {
        out_state->data = static_cast<uint8_t *>(std::malloc(bytes.size()));
        if (!out_state->data) {
            return 0;
        }
        std::memcpy(out_state->data, bytes.data(), bytes.size());
        out_state->size = bytes.size();
    }
    return 1;
}

void au_inst_free_state(void *, AudioPluginHostBlob *state) {
    if (!state) {
        return;
    }
    std::free(state->data);
    state->data = nullptr;
    state->size = 0;
}

int au_inst_set_state(void *user_data, const uint8_t *data, size_t size) {
    auto *inst = static_cast<au_backend::AuInstance *>(user_data);
    return (inst && inst->set_state(data, size)) ? 1 : 0;
}

int au_inst_has_ui(void *user_data) {
    auto *inst = static_cast<au_backend::AuInstance *>(user_data);
    return inst ? inst->has_ui() : AUDIO_PLUGIN_HOST_UI_NONE;
}

int au_inst_open_ui(void *user_data, const char *window_api, void *parent_window,
                    const AudioPluginHostUiHostCallbacks *callbacks, int32_t *out_width, int32_t *out_height,
                    int *out_resizable) {
    auto *inst = static_cast<au_backend::AuInstance *>(user_data);
    return (inst && inst->open_ui(window_api, parent_window, callbacks, out_width, out_height, out_resizable)) ? 1 : 0;
}

void au_inst_resize_ui(void *user_data, int32_t width, int32_t height) {
    if (auto *inst = static_cast<au_backend::AuInstance *>(user_data)) {
        inst->resize_ui(width, height);
    }
}

void au_inst_poll_ui(void *user_data) {
    if (auto *inst = static_cast<au_backend::AuInstance *>(user_data)) {
        inst->poll_ui();
    }
}

void au_inst_close_ui(void *user_data) {
    if (auto *inst = static_cast<au_backend::AuInstance *>(user_data)) {
        inst->close_ui();
    }
}

// --- Backend vtable wrappers ---

void au_backend_set_search_path(void *user_data, const char *path) {
    auto *state = static_cast<AuBackendState *>(user_data);
    if (!state) {
        return;
    }
    std::string sp = path ? path : "";
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        state->search_path = sp;
    }
    au_backend::register_components_in_search_path(sp);
}

int au_backend_can_load(void *, const char *uri) {
    if (!uri) {
        return 0;
    }
    AudioComponentDescription desc{};
    return au_backend::parse_au_uri(uri, desc) ? 1 : 0;
}

int au_backend_get_plugins(void *user_data, int include_names, AudioPluginHostPluginList *out_list) {
    auto *state = static_cast<AuBackendState *>(user_data);
    if (!state || !out_list) {
        return 0;
    }

    std::string search_path;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        search_path = state->search_path;
    }

    const auto plugins = au_backend::scan_plugins(search_path, include_names != 0);
    out_list->count = plugins.size();
    out_list->items = nullptr;
    if (!plugins.empty()) {
        out_list->items =
            static_cast<AudioPluginHostPluginInfo *>(std::calloc(plugins.size(), sizeof(AudioPluginHostPluginInfo)));
        if (!out_list->items) {
            out_list->count = 0;
            return 0;
        }
        for (size_t i = 0; i < plugins.size(); ++i) {
            out_list->items[i].uri = dup_cstr(plugins[i].uri);
            out_list->items[i].name = dup_cstr(plugins[i].name);
            out_list->items[i].format_id = dup_cstr("au");
        }
    }
    return 1;
}

void au_backend_free_plugin_list(void *, AudioPluginHostPluginList *list) {
    if (!list || !list->items) {
        return;
    }
    for (size_t i = 0; i < list->count; ++i) {
        std::free(const_cast<char *>(list->items[i].uri));
        std::free(const_cast<char *>(list->items[i].name));
        std::free(const_cast<char *>(list->items[i].format_id));
    }
    std::free(list->items);
    list->items = nullptr;
    list->count = 0;
}

int au_backend_get_plugin_name(void *user_data, const char *uri, char *out_buf, size_t buf_size) {
    auto *state = static_cast<AuBackendState *>(user_data);
    if (!state || !uri || !out_buf || buf_size == 0) {
        return 0;
    }
    std::string search_path;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        search_path = state->search_path;
    }
    const std::string name = au_backend::resolve_plugin_name(search_path, uri);
    if (name.empty()) {
        return 0;
    }
    std::snprintf(out_buf, buf_size, "%s", name.c_str());
    return 1;
}

int au_backend_create_instance(void *user_data, double sample_rate, int32_t block_size,
                               AudioPluginHostBackendInstance *out_inst) {
    auto *state = static_cast<AuBackendState *>(user_data);
    if (!state || !out_inst) {
        return 0;
    }

    std::string search_path;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        search_path = state->search_path;
    }

    auto *inst = new au_backend::AuInstance(sample_rate, block_size, std::move(search_path));

    std::memset(out_inst, 0, sizeof(*out_inst));
    out_inst->user_data = inst;
    out_inst->load_plugin = au_inst_load_plugin;
    out_inst->prepare = au_inst_prepare;
    out_inst->activate = au_inst_activate;
    out_inst->deactivate = au_inst_deactivate;
    out_inst->perform = au_inst_perform;
    out_inst->get_input_channel_count = au_inst_get_in_ch;
    out_inst->get_output_channel_count = au_inst_get_out_ch;
    out_inst->get_input_channel_buffer = au_inst_get_in_buf;
    out_inst->get_output_channel_buffer = au_inst_get_out_buf;
    out_inst->get_input_midi_count = au_inst_get_in_midi;
    out_inst->get_output_midi_count = au_inst_get_out_midi;
    out_inst->write_midi_in = au_inst_write_midi_in;
    out_inst->read_midi_out = au_inst_read_midi_out;
    out_inst->get_input_parameter_count = au_inst_get_in_param_count;
    out_inst->get_output_parameter_count = au_inst_get_out_param_count;
    out_inst->get_input_parameter_info = au_inst_get_in_param_info;
    out_inst->get_output_parameter_info = au_inst_get_out_param_info;
    out_inst->free_parameter_info = au_inst_free_param_info;
    out_inst->get_input_parameter_value = au_inst_get_in_param_value;
    out_inst->set_input_parameter_value = au_inst_set_in_param_value;
    out_inst->get_output_parameter_value = au_inst_get_out_param_value;
    out_inst->set_output_parameter_value = au_inst_set_out_param_value;
    out_inst->get_presets = au_inst_get_presets;
    out_inst->free_string_list = au_inst_free_string_list;
    out_inst->load_preset = au_inst_load_preset;
    out_inst->dump_info = au_inst_dump_info;
    out_inst->destroy = au_inst_destroy;
    out_inst->get_state = au_inst_get_state;
    out_inst->free_state = au_inst_free_state;
    out_inst->set_state = au_inst_set_state;
    out_inst->has_ui = au_inst_has_ui;
    out_inst->open_ui = au_inst_open_ui;
    out_inst->resize_ui = au_inst_resize_ui;
    out_inst->poll_ui = au_inst_poll_ui;
    out_inst->close_ui = au_inst_close_ui;
    return 1;
}

void au_backend_destroy(void *user_data) {
    delete static_cast<AuBackendState *>(user_data);
}

} // namespace

extern "C" AUDIO_PLUGIN_HOST_BACKEND_EXPORT int audio_plugin_host_create_backend(AudioPluginHostBackend *out_backend) {
    if (!out_backend) {
        return 0;
    }

    auto *state = new AuBackendState();
    std::memset(out_backend, 0, sizeof(*out_backend));
    out_backend->abi_version = AUDIO_PLUGIN_HOST_BACKEND_ABI_VERSION;
    out_backend->format_id = "au";
    out_backend->display_name = "AU";
    out_backend->user_data = state;
    out_backend->set_search_path = au_backend_set_search_path;
    out_backend->can_load = au_backend_can_load;
    out_backend->get_plugins = au_backend_get_plugins;
    out_backend->free_plugin_list = au_backend_free_plugin_list;
    out_backend->get_plugin_name = au_backend_get_plugin_name;
    out_backend->create_instance = au_backend_create_instance;
    out_backend->destroy = au_backend_destroy;
    return 1;
}
