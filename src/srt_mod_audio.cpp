#include "srt_mod_audio.h"
#include "srt_mod.h"
#include "stream_sender.h"

#include <iostream>
#include <string>
#include <vector>

#include <jack/jack.h>

#define MSG(contents) \
    std::cerr << "srt-mod audio: " << contents << "\n"

// LPCM carries at most 8 channels
static const int MAX_CHANNELS = 8;
// 0.5 s of buffering between the JACK thread and the sender thread
static const double RING_SECONDS = 0.5;

static jack_client_t* jack_client = NULL;
static std::vector<jack_port_t*> jack_ports;
static AudioSource* source = NULL;
static int num_channels = 0;

static int jack_process_callback(jack_nframes_t nframes, void* arg) {
    (void)arg;
    if (!srt_mod_running.load(std::memory_order_relaxed) || !source) {
        return 0;
    }
    float* planes[MAX_CHANNELS];
    for (int ch = 0; ch < num_channels; ch++) {
        planes[ch] = (float*)jack_port_get_buffer(jack_ports[ch], nframes);
    }
    if (!source->ring.push_interleaved(planes, num_channels, nframes)) {
        source->overruns.fetch_add(1, std::memory_order_relaxed);
    }
    return 0;
}

static void jack_shutdown_callback(void* arg) {
    (void)arg;
    // JACK is gone: the process callback will never run again. Leave the
    // source attached (the sender simply sees no new samples); cleanup_jack
    // releases everything.
    MSG("JACK server shut down unexpectedly");
}

static void release() {
    if (jack_client) {
        jack_deactivate(jack_client);
        jack_client_close(jack_client);
        jack_client = NULL;
    }
    jack_ports.clear();
    // the JACK thread is stopped: now detach from the sender thread
    StreamSender* sender = srt_mod_screen_sender();
    if (sender) sender->set_audio(NULL);
    delete source;
    source = NULL;
    num_channels = 0;
}

void initialize_jack(const char** output_ports, int channel_count) {
    if (jack_client) {
        MSG("JACK client already running, call cleanup_audio() first");
        return;
    }
    if (channel_count <= 0 || channel_count > MAX_CHANNELS) {
        MSG("JACK: channel count must be 1.." << MAX_CHANNELS << ", continuing without audio");
        return;
    }

    jack_status_t status;
    jack_client = jack_client_open("srt-mod", JackNoStartServer, &status);
    if (!jack_client) {
        MSG("JACK: could not open client (server not running?), continuing without audio");
        return;
    }

    for (int i = 0; i < channel_count; i++) {
        std::string port_name = "input_" + std::to_string(i + 1);
        jack_port_t* port = jack_port_register(jack_client, port_name.c_str(),
            JACK_DEFAULT_AUDIO_TYPE, JackPortIsInput, 0);
        if (!port) {
            MSG("JACK: failed to register port " << port_name << ", continuing without audio");
            release();
            return;
        }
        jack_ports.push_back(port);
    }
    num_channels = channel_count;

    int rate = (int)jack_get_sample_rate(jack_client);
    source = new AudioSource(num_channels, rate, (size_t)(rate * RING_SECONDS));

    jack_set_process_callback(jack_client, jack_process_callback, NULL);
    jack_on_shutdown(jack_client, jack_shutdown_callback, NULL);

    if (jack_activate(jack_client)) {
        MSG("JACK: failed to activate client, continuing without audio");
        release();
        return;
    }

    const char* own_name = jack_get_client_name(jack_client);
    for (int i = 0; i < num_channels; i++) {
        std::string our_port = std::string(own_name) + ":input_" + std::to_string(i + 1);
        if (jack_connect(jack_client, output_ports[i], our_port.c_str()) != 0) {
            MSG("JACK: could not connect " << output_ports[i] << " (connect manually)");
        }
    }

    reattach_jack_audio();
    MSG("JACK client initialized (" << num_channels << " channels, " << rate << " Hz)");
}

void reattach_jack_audio() {
    StreamSender* sender = srt_mod_screen_sender();
    if (sender && source) sender->set_audio(source);
}

bool jack_audio_active() {
    return jack_client != NULL;
}

void cleanup_jack() {
    if (jack_client || source) {
        release();
        MSG("JACK client closed");
    }
}
