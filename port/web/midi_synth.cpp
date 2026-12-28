// Plays the game's MIDI music in the browser, which has no sequencer:
// TinySoundFont (config/web.json) renders the file with the instruments of
// the SoundFont that tools/build_web.py puts at /soundfont/gm.sf2.
//
// mci.cpp calls midi_start and midi_stop with the audio device locked, and
// midi_fill from the audio callback.

#include "midi_synth.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#define TSF_IMPLEMENTATION
#include "tsf.h"
#define TML_IMPLEMENTATION
#include "tml.h"

enum {
    MIDI_RATE = 44100,
    MIDI_VOICES = 96,
    MIDI_BLOCK = 64,            // frames between looks at the events
    MIDI_TAIL = 4 * MIDI_RATE,  // longest wait for the last notes to fade
};

static tsf* synth = 0;
static tml_message* song = 0;
static tml_message* next_event = 0;
static double song_ms = 0;
static int tail_left = 0;
static int channel_volume[16];
static int channel_expression[16];

// Goes through fopen's stand-in, which takes the game's Windows paths.
static void* read_file(const char* path, int* size) {
    *size = 0;
    FILE* file = fopen(path, "rb");
    if (file == 0)
        return 0;
    fseek(file, 0, SEEK_END);
    long length = ftell(file);
    fseek(file, 0, SEEK_SET);
    void* data = length > 0 ? malloc(length) : 0;
    if (data != 0 && fread(data, 1, length, file) == (size_t) length) {
        *size = (int) length;
    } else {
        free(data);
        data = 0;
    }
    fclose(file);
    return data;
}

static tml_message* load_song(const char* path) {
    int size;
    void* data = read_file(path, &size);
    tml_message* loaded = data != 0 ? tml_load_memory(data, size) : 0;
    free(data);
    return loaded;
}

// TinySoundFont reads some settings differently from the SoundFont 2.01
// standard and from FluidSynth. Together these left the triangle of open.mid
// ringing over the other instruments:
// - it applies a tenth of an instrument's attenuation; synthesizers apply
//   0.4 of it, as the hardware these files were made for did;
// - its volume decay and release fall 80 dB in the time given, not 100 dB;
// - its low-pass filter peaks by 3 dB where the standard has none.
static void correct_instruments(void) {
    const float fade = 0.8f;
    for (int i = 0; i < synth->presetNum; ++i) {
        for (int j = 0; j < synth->presets[i].regionNum; ++j) {
            tsf_region* region = &synth->presets[i].regions[j];
            region->attenuation *= 4.0f;
            region->initialFilterQ -= 30;
            region->ampenv.release *= fade;
            // Still in timecents when it depends on the key.
            if (region->ampenv.keynumToDecay != 0)
                region->ampenv.decay += 1200.0f * log2f(fade);
            else
                region->ampenv.decay *= fade;
        }
    }
}

static int load_synth(void) {
    static int tried = 0;
    if (tried == 0) {
        tried = 1;
        int size;
        void* data = read_file("/soundfont/gm.sf2", &size);
        synth = data != 0 ? tsf_load_memory(data, size) : 0;
        free(data);
        if (synth != 0) {
            // The loudest moment of the game's 25 songs is 8.8 dB over full scale.
            tsf_set_output(synth, TSF_STEREO_INTERLEAVED, MIDI_RATE, -9.0f);
            tsf_set_max_voices(synth, MIDI_VOICES);
            correct_instruments();
        }
    }
    return synth != 0;
}

// TinySoundFont lowers soft notes by half the decibels that SoundFont 2.01
// (8.4.1) asks for. This adds the other half to the note just started.
static void start_note(int channel, int key, float velocity) {
    unsigned int index = synth->voicePlayIndex;
    tsf_channel_note_on(synth, channel, key, velocity);
    if (velocity <= 0 || synth->voicePlayIndex == index)
        return;
    for (int i = 0; i < synth->voiceNum; ++i) {
        tsf_voice* voice = &synth->voices[i];
        if (voice->playingPreset != -1 && voice->playIndex == index)
            voice->noteGainDB += tsf_gainToDecibels(velocity);
    }
}

// Volume and expression are squared in the standard (8.4.5 and 8.4.7), where
// TinySoundFont's own handling cubes them.
static void set_channel_volume(int channel) {
    float gain = channel_volume[channel] / 127.0f * (channel_expression[channel] / 127.0f);
    tsf_channel_set_volume(synth, channel, gain * gain);
}

static void send_event(const tml_message* event, int notes) {
    switch (event->type) {
        case TML_PROGRAM_CHANGE:
            tsf_channel_set_presetnumber(synth, event->channel, event->program, event->channel == 9);
            break;
        case TML_NOTE_ON:
            if (notes != 0)
                start_note(event->channel, event->key, event->velocity / 127.0f);
            break;
        case TML_NOTE_OFF:
            tsf_channel_note_off(synth, event->channel, event->key);
            break;
        case TML_PITCH_BEND:
            tsf_channel_set_pitchwheel(synth, event->channel, event->pitch_bend);
            break;
        case TML_CONTROL_CHANGE:
            if (event->control == TML_VOLUME_MSB) {
                channel_volume[event->channel] = event->control_value;
                set_channel_volume(event->channel);
            } else if (event->control == TML_EXPRESSION_MSB) {
                channel_expression[event->channel] = event->control_value;
                set_channel_volume(event->channel);
            } else {
                tsf_channel_midi_control(synth, event->channel, event->control, event->control_value);
            }
            break;
    }
}

int midi_can_play(const char* path) {
    if (path == 0 || load_synth() == 0)
        return 0;
    tml_message* probe = load_song(path);
    if (probe == 0)
        return 0;
    tml_free(probe);
    return 1;
}

void midi_stop(void) {
    if (song != 0)
        tml_free(song);
    song = 0;
    next_event = 0;
}

int midi_start(const char* path, unsigned int offset_ms) {
    midi_stop();
    if (load_synth() == 0)
        return 0;
    song = load_song(path);
    if (song == 0)
        return 0;
    tsf_reset(synth);
    for (int channel = 0; channel < 16; ++channel) {
        tsf_channel_set_presetnumber(synth, channel, 0, channel == 9);
        channel_volume[channel] = 100;
        channel_expression[channel] = 127;
        set_channel_volume(channel);
    }
    // Up to the offset, only what sets the channels up.
    for (next_event = song; next_event != 0 && next_event->time < offset_ms; next_event = next_event->next)
        send_event(next_event, 0);
    song_ms = offset_ms;
    tail_left = MIDI_TAIL;
    return 1;
}

int midi_fill(short* out, int frames) {
    int done = 0;
    while (song != 0 && done < frames) {
        for (; next_event != 0 && next_event->time <= song_ms; next_event = next_event->next)
            send_event(next_event, 1);
        int count = frames - done < MIDI_BLOCK ? frames - done : MIDI_BLOCK;
        if (next_event == 0) {
            if (tail_left <= 0 || tsf_active_voice_count(synth) == 0) {
                midi_stop();
                break;
            }
            tail_left -= count;
        }
        tsf_render_short(synth, out + done * 2, count, 0);
        song_ms += count * 1000.0 / MIDI_RATE;
        done += count;
    }
    return done;
}
