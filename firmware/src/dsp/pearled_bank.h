/* SPDX-License-Identifier: GPL-3.0-only */
#ifndef PEARLED_BANK_H
#define PEARLED_BANK_H

#include <stdint.h>

#define PEARLED_ROOT_COUNT       12u
#define PEARLED_FIRST_NOTE       39u
#define PEARLED_NOTE_STEP        6u
#define PEARLED_SAMPLE_RATE      24000u
#define PEARLED_FRAMES           72000u
#define PEARLED_BLOCK_BYTES      256u
#define PEARLED_BLOCK_FRAMES     505u
#define PEARLED_BLOCKS_PER_ROOT  143u
#define PEARLED_ROOT_BYTES       (PEARLED_BLOCKS_PER_ROOT * PEARLED_BLOCK_BYTES)

extern const uint8_t pearled_bank_data[PEARLED_ROOT_COUNT * PEARLED_ROOT_BYTES];

#endif
