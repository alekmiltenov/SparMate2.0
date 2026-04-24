#include "combo_engine.h"

#include "config.h"

#define ARRAY_COUNT(array) (sizeof(array) / sizeof((array)[0]))

static const Combo EASY_COMBOS[] = {
  { { Jab(), Cross(), END() }, 2 },
  { { Jab(), Jab(), END() }, 2 },
  { { Jab(), Jab(), Cross(), END() }, 3 },
  { { Jab(), Cross(), Jab(), END() }, 3 },
  { { Jab(), Cross(), LeftHook(), END() }, 3 },
  { { Jab(), RightHook(), Jab(), RightUpper(), END() }, 4 },
};

static const Combo NORMAL_COMBOS[] = {
  { { Jab(), Cross(), Jab(), END() }, 3 },
  { { Jab(), Jab(), Cross(), LeftHook(), END() }, 4 },
  { { Jab(), RightHook(), LeftHook(), RightUpper(), END() }, 4 },
  { { Jab(), Cross(), LeftHook(), RightHook(), END() }, 4 },
  { { Jab(), Cross(), JabFeint(), LeftHook(), RightHook(), END() }, 5 },
  { { Jab(), Cross(), LeftHook(), RightHook(), LeftHook(), END() }, 5 },
};

static const Combo ADVANCED_COMBOS[] = {
  { { LeftHook(), Cross(), Jab(), LeftHook(), END() }, 4 },
  { { RightHook(), LeftHook(), Cross(), Jab(), END() }, 4 },
  { { Jab(), JabFeint(), Cross(), LeftHook(), RightUpper(), END() }, 5 },
};

static const Combo PRO_COMBOS[] = {
  { { Jab(), Cross(), LeftHook(), RightHook(), LeftUpper(), RightUpper() }, 6 },
  { { Jab(), CrossFeint(), Cross(), LeftHook(), RightUpper(), END() }, 5 },
  { { RightHook(), LeftHook(), Cross(), Jab(), LeftUpper(), END() }, 5 },
};

static const DifficultyConfig DIFFICULTY_TABLE[] = {
  { nullptr, 0, 0, 0 },
  { EASY_COMBOS, static_cast<uint8_t>(ARRAY_COUNT(EASY_COMBOS)), EASY_PUNCH_TIMEOUT_MS, EASY_COMBO_TIMEOUT_MS },
  { NORMAL_COMBOS, static_cast<uint8_t>(ARRAY_COUNT(NORMAL_COMBOS)), NORMAL_PUNCH_TIMEOUT_MS, NORMAL_COMBO_TIMEOUT_MS },
  { ADVANCED_COMBOS, static_cast<uint8_t>(ARRAY_COUNT(ADVANCED_COMBOS)), ADVANCED_PUNCH_TIMEOUT_MS, ADVANCED_COMBO_TIMEOUT_MS },
  { PRO_COMBOS, static_cast<uint8_t>(ARRAY_COUNT(PRO_COMBOS)), PRO_PUNCH_TIMEOUT_MS, PRO_COMBO_TIMEOUT_MS },
};

const DifficultyConfig* combo_get_config(uint8_t difficulty) {
  if (difficulty < DIFFICULTY_EASY || difficulty > DIFFICULTY_PRO) {
    return nullptr;
  }

  return &DIFFICULTY_TABLE[difficulty];
}

const Combo* combo_pick_random(const DifficultyConfig* cfg) {
  if (cfg == nullptr || cfg->combos == nullptr || cfg->comboCount == 0) {
    return nullptr;
  }

  uint8_t index = static_cast<uint8_t>(random(0, cfg->comboCount));
  return &cfg->combos[index];
}
