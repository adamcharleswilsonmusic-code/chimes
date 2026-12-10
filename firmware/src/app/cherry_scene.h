/* SPDX-License-Identifier: GPL-3.0-only */
#ifndef FM1_CHERRY_SCENE_H
#define FM1_CHERRY_SCENE_H
#include "../dsp/cherry_audio.h"

void cherry_scene_init(void);
void cherry_scene_draw(uint16_t *pixels, const CherrySnapshot *scene, unsigned preset);

#endif
