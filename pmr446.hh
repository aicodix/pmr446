/*
Every channel of PMR446 at once, from an RTL-SDR dongle, in WebAssembly

Copyright 2019 Ahmet Inan <inan@aicodix.de>
*/

#pragma once

extern "C" {

__attribute__((visibility("default")))
void _start();

__attribute__((visibility("default")))
void toggle_rainbow();

__attribute__((visibility("default")))
void change_irate(int);

__attribute__((visibility("default")))
void change_orate(int);

__attribute__((visibility("default")))
void change_color(int);

__attribute__((visibility("default")))
void process_input();

__attribute__((visibility("default")))
int input_length();

__attribute__((visibility("default")))
unsigned char *input_pointer();

__attribute__((visibility("default")))
int output_length();

__attribute__((visibility("default")))
int output_count();

__attribute__((visibility("default")))
float *output_pointer();

__attribute__((visibility("default")))
void consumed_output(int);

__attribute__((visibility("default")))
void change_rf_top(int);

__attribute__((visibility("default")))
void change_band_top(int);

__attribute__((visibility("default")))
void change_squelch(int);

__attribute__((visibility("default")))
void change_channels(int);

__attribute__((visibility("default")))
void change_mix(int);

__attribute__((visibility("default")))
void change_spread(int);

__attribute__((visibility("default")))
void change_tone(int, int, int);

__attribute__((visibility("default")))
int tone_count();

__attribute__((visibility("default")))
int *tone_pointer();

__attribute__((visibility("default")))
int channel_count();

__attribute__((visibility("default")))
int channel_values();

__attribute__((visibility("default")))
float *channel_pointer();

__attribute__((visibility("default")))
int band_reach();

__attribute__((visibility("default")))
void tuned();

__attribute__((visibility("default")))
void moved();

__attribute__((visibility("default")))
void set_shift(int);

__attribute__((visibility("default")))
void set_view(int, int);

__attribute__((visibility("default")))
void expect_move(int, int);

__attribute__((visibility("default")))
void move_band(int);

__attribute__((visibility("default")))
void apply_moves(int);

__attribute__((visibility("default")))
int moves_arrived();

__attribute__((visibility("default")))
int scope_length();

__attribute__((visibility("default")))
int scope_width();

__attribute__((visibility("default")))
int scope_height();

__attribute__((visibility("default")))
int *scope_pointer();

__attribute__((visibility("default")))
int spectrum_length();

__attribute__((visibility("default")))
int spectrum_width();

__attribute__((visibility("default")))
int spectrum_height();

__attribute__((visibility("default")))
int *spectrum_pointer();

__attribute__((visibility("default")))
int spectrogram_length();

__attribute__((visibility("default")))
int spectrogram_width();

__attribute__((visibility("default")))
int spectrogram_height();

__attribute__((visibility("default")))
int *spectrogram_pointer();

__attribute__((visibility("default")))
int band_length();

__attribute__((visibility("default")))
int band_width();

__attribute__((visibility("default")))
int band_height();

__attribute__((visibility("default")))
int *band_pointer();

__attribute__((visibility("default")))
int bandgram_length();

__attribute__((visibility("default")))
int bandgram_width();

__attribute__((visibility("default")))
int bandgram_height();

__attribute__((visibility("default")))
int *bandgram_pointer();

}

