#ifndef COMBO_ENGINE_H
#define COMBO_ENGINE_H

#include "types.h"

#define MAX_MOVES 6
#define MAX_COMBOS 6

struct Combo {
  Move moves[MAX_MOVES];
  uint8_t count;
};

struct DifficultyConfig {
  const Combo* combos;
  uint8_t comboCount;
  uint16_t punchTimeoutMs;
  uint16_t comboTimeoutMs;
};

const DifficultyConfig* combo_get_config(uint8_t difficulty);
const Combo* combo_pick_random(const DifficultyConfig* cfg);

#endif
