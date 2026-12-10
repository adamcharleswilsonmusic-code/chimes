/* SPDX-License-Identifier: GPL-3.0-only */
#ifndef CHERRY_FX_H
#define CHERRY_FX_H

void cherry_fx_init(void);
void cherry_fx_set(unsigned echo_mix, unsigned echo_time, unsigned room_mix, unsigned room_decay);
void cherry_fx_set_detail(unsigned echo_feedback, unsigned echo_filter, unsigned room_damping, unsigned room_width);
unsigned cherry_fx_delay_ms(unsigned percent);
unsigned cherry_fx_decay_ms(unsigned percent);
unsigned cherry_fx_filter_hz(unsigned percent);
void cherry_fx_process(float *left, float *right, unsigned frames);

#endif
