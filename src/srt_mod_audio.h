#ifndef __SRT_MOD_AUDIO_H__
#define __SRT_MOD_AUDIO_H__

// Opens a JACK client with one input per entry of `output_ports`, connects
// each to the named output port, and feeds the screen sender's audio.
void initialize_jack(const char** output_ports, int num_channels);
void cleanup_jack();
bool jack_audio_active();

// Re-attach the running audio source to a (re)created screen sender.
void reattach_jack_audio();

#endif
