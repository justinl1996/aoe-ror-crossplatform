#ifndef MIDI_SYNTH_H
#define MIDI_SYNTH_H

// midi_synth.cpp: MIDI files as 16-bit stereo at 44100 Hz.

int midi_can_play(const char* path);
int midi_start(const char* path, unsigned int offset_ms);
// Returns the frames written: fewer than asked for when the song has ended.
int midi_fill(short* out, int frames);
void midi_stop(void);

#endif // MIDI_SYNTH_H
