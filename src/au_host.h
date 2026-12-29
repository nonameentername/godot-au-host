#ifndef GODOT_AU_HOST_H
#define GODOT_AU_HOST_H

#include "audio_plugin_host_backend.h"

#include <AudioToolbox/AudioToolbox.h>
#include <CoreFoundation/CoreFoundation.h>

#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace au_backend {

struct DiscoveredPlugin {
    std::string uri;
    std::string name;
};

struct AuParamChoice {
    std::string label;
    float value = 0.0f;
};

struct AuParam {
    AudioUnitParameterID id = 0;
    AudioUnitScope scope = kAudioUnitScope_Global;
    AudioUnitElement element = 0;
    std::string symbol;
    std::string name;
    std::string module;
    std::string unit;
    float min_value = 0.0f;
    float max_value = 1.0f;
    float default_value = 0.0f;
    float current_value = 0.0f;
    int32_t step_count = 0;
    uint32_t flags = AUDIO_PLUGIN_HOST_PARAM_FLAG_NONE;
    std::vector<AuParamChoice> choices;
};

struct AuPresetEntry {
    SInt32 number = 0;
    std::string name;
};

std::string format_au_uri(const AudioComponentDescription &desc);
bool parse_au_uri(const std::string &uri, AudioComponentDescription &out_desc);

void register_components_in_search_path(const std::string &search_path);
std::vector<DiscoveredPlugin> scan_plugins(const std::string &search_path, bool include_names);
std::string resolve_plugin_name(const std::string &search_path, const std::string &uri);

class AuInstance {
public:
    AuInstance(double sample_rate, int32_t block_size, std::string search_path);
    ~AuInstance();

    AuInstance(const AuInstance &) = delete;
    AuInstance &operator=(const AuInstance &) = delete;

    bool load_plugin(const std::string &uri);
    bool prepare(int32_t max_frames);
    bool activate();
    void deactivate();
    int32_t perform(int32_t frames);

    int32_t get_input_channel_count() const;
    int32_t get_output_channel_count() const;
    float *get_input_channel_buffer(int32_t channel);
    float *get_output_channel_buffer(int32_t channel);

    int32_t get_input_midi_count() const;
    int32_t get_output_midi_count() const;
    void write_midi_in(int32_t bus, const AudioPluginHostMidiEvent &event);
    bool read_midi_out(int32_t bus, AudioPluginHostMidiEvent &out_event);

    int32_t get_input_parameter_count() const;
    int32_t get_output_parameter_count() const;
    bool get_input_parameter_info(int32_t index, AudioPluginHostParamInfo *out_info) const;
    bool get_output_parameter_info(int32_t index, AudioPluginHostParamInfo *out_info) const;
    static void free_parameter_info(AudioPluginHostParamInfo *info);

    float get_input_parameter_value(int32_t index) const;
    void set_input_parameter_value(int32_t index, float value);
    float get_output_parameter_value(int32_t index) const;
    void set_output_parameter_value(int32_t index, float value);

    std::vector<std::string> get_presets() const;
    bool load_preset(const std::string &preset_name);

    void dump_info() const;

    bool get_state(std::vector<uint8_t> &out_data);
    bool set_state(const uint8_t *data, size_t size);

    int has_ui() const;
    bool open_ui(const char *window_api, void *parent_window, const AudioPluginHostUiHostCallbacks *callbacks,
                 int32_t *out_width, int32_t *out_height, int *out_resizable);
    void resize_ui(int32_t width, int32_t height);
    void poll_ui();
    void close_ui();

private:
    static OSStatus input_render_callback(void *in_ref_con, AudioUnitRenderActionFlags *io_action_flags,
                                          const AudioTimeStamp *in_time_stamp, UInt32 in_bus_number,
                                          UInt32 in_number_frames, AudioBufferList *io_data);

    void query_buses();
    void query_parameters();
    void query_presets();
    void refresh_parameter_values();
    void fill_param_info(int32_t index, const AuParam &p, AudioPluginHostParamInfo *out_info) const;
    void unload_plugin();

    double sample_rate = 48000.0;
    int32_t block_size = 512;
    int32_t max_frames = 0;
    std::string search_path;

    std::string plugin_uri;
    std::string plugin_name;
    AudioComponentDescription desc{};
    AudioComponent component = nullptr;
    AudioUnit audio_unit = nullptr;

    bool initialized = false;
    bool prepared = false;
    bool render_callback_installed = false;
    double sample_time = 0.0;

    int32_t input_channel_count = 0;
    int32_t output_channel_count = 0;
    int32_t input_midi_count = 0;
    int32_t output_midi_count = 0;

    std::vector<std::vector<float>> input_buffers;
    std::vector<std::vector<float>> output_buffers;
    std::vector<uint8_t> output_abl_storage;

    std::vector<AuParam> input_params;
    std::vector<AuParam> output_params;
    std::vector<AuPresetEntry> presets;

    mutable std::mutex param_mutex;
    std::vector<std::pair<int32_t, float>> pending_param_changes;

    mutable std::mutex midi_mutex;
    std::deque<AudioPluginHostMidiEvent> midi_in_queue;
    std::deque<AudioPluginHostMidiEvent> midi_out_queue;

    bool ui_open = false;
    void *ui_factory = nullptr;
    void *ui_view = nullptr;
    int32_t last_ui_width = 0;
    int32_t last_ui_height = 0;
    AudioPluginHostUiHostCallbacks ui_callbacks{};
};

} // namespace au_backend

#endif /* GODOT_AU_HOST_H */
