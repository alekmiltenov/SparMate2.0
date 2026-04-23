#include "state_machine.h"

#include "combo_engine.h"
#include "comms.h"
#include "config.h"
#include "reaction.h"
#include "servo_control.h"

static RobotState currentState = STATE_STARTUP;
static uint8_t currentDifficulty = DIFFICULTY_NONE;
static const DifficultyConfig* currentConfig = nullptr;
static const Combo* currentCombo = nullptr;
static uint8_t currentMoveIndex = 0;
static GuardCommand lastCmds[3] = { GUARD_NONE, GUARD_NONE, GUARD_NONE };
static uint8_t cmdIndex = 0;

static uint32_t stateEntryTime = 0;
static uint32_t readyTimerStart = 0;
static uint16_t readyDelayMs = 0;
static uint32_t punchPauseStart = 0;
static uint16_t punchPauseDelayMs = 0;
static uint16_t cooldownDelayMs = 0;
static uint8_t pendingDifficulty = 0;
static uint32_t lastPressTime = 0;
static uint32_t lastReactionTime = 0;
static uint16_t reactionInterval = 0;

static bool waitingBetweenPunches = false;
static bool moveActive = false;
static bool selectingDifficulty = false;

static uint32_t statusBlinkStart = 0;
static bool statusBlinkOn = false;
static uint32_t reactionFlashStart = 0;
static bool reactionFlashActive = false;

static void transition_to(RobotState nextState, uint32_t now);

static uint16_t jittered_interval(uint16_t baseMs) {
  int16_t jitter = random(-JITTER_MS, JITTER_MS);
  int32_t adjustedMs = static_cast<int32_t>(baseMs) + jitter;

  if (adjustedMs < 50) adjustedMs = 50;
  if (adjustedMs > UINT16_MAX) adjustedMs = UINT16_MAX;

  return static_cast<uint16_t>(adjustedMs);
}

static void update_difficulty_leds(uint8_t diff) {
  digitalWrite(LED_DIFF_1, diff >= 1);
  digitalWrite(LED_DIFF_2, diff >= 2);
  digitalWrite(LED_DIFF_3, diff >= 3);
  digitalWrite(LED_DIFF_4, diff >= 4);
}

static void update_leds(uint32_t now) {
  if (reactionFlashActive && now - reactionFlashStart < LED_REACTION_FLASH_MS) {
    digitalWrite(LED_REACTION_PIN, HIGH);
  } else {
    reactionFlashActive = false;
    digitalWrite(LED_REACTION_PIN, LOW);
  }

  if (currentState == STATE_FIGHTING || currentState == STATE_REACTING) {
    bool blink = ((now / 500) % 2);

    digitalWrite(LED_DIFF_1, blink && currentDifficulty >= 1);
    digitalWrite(LED_DIFF_2, blink && currentDifficulty >= 2);
    digitalWrite(LED_DIFF_3, blink && currentDifficulty >= 3);
    digitalWrite(LED_DIFF_4, blink && currentDifficulty >= 4);

    if (now - statusBlinkStart >= LED_STATUS_BLINK_MS) {
      statusBlinkStart = now;
      statusBlinkOn = !statusBlinkOn;
      digitalWrite(LED_STATUS_PIN, statusBlinkOn ? HIGH : LOW);
    }
    return;
  }

  if (currentState == STATE_IDLE || currentState == STATE_READY) {
    digitalWrite(LED_STATUS_PIN, HIGH);
  } else {
    digitalWrite(LED_STATUS_PIN, LOW);
  }
}

static void reset_combo_runtime() {
  currentCombo = nullptr;
  currentMoveIndex = 0;
  waitingBetweenPunches = false;
  moveActive = false;
  punchPauseStart = 0;
  punchPauseDelayMs = 0;
}

static void emergency_stop(uint32_t now) {
  servo_home_all();
  reset_combo_runtime();
  currentDifficulty = DIFFICULTY_NONE;
  currentConfig = nullptr;
  update_difficulty_leds(0);
  readyDelayMs = 0;
  readyTimerStart = now;
  transition_to(STATE_IDLE, now);
}

static void set_difficulty(uint8_t difficulty, uint32_t now) {
  const DifficultyConfig* cfg = combo_get_config(difficulty);
  if (cfg == nullptr) {
    return;
  }

  currentDifficulty = difficulty;
  currentConfig = cfg;
  readyTimerStart = now;
  readyDelayMs = jittered_interval(cfg->comboTimeoutMs);
  update_difficulty_leds(difficulty);
  transition_to(STATE_READY, now);
}

static void select_difficulty_from_inputs(uint32_t now) {
  uint8_t uartDifficulty = comms_take_difficulty_override();
  if (uartDifficulty != DIFFICULTY_NONE) {
    pendingDifficulty = 0;
    update_difficulty_leds(0);
    selectingDifficulty = false;
    lastPressTime = 0;
    set_difficulty(uartDifficulty, now);
    return;
  }

  if (selectingDifficulty && (now - lastPressTime >= 2000)) {
    selectingDifficulty = false;

    if (pendingDifficulty != 0) {
      uint8_t selectedDifficulty = pendingDifficulty;
      Serial.print("[DIFF] Selected: ");
      Serial.println(selectedDifficulty);
      pendingDifficulty = 0;
      update_difficulty_leds(0);
      set_difficulty(selectedDifficulty, now);
    }
  }

  if (button_mode_pressed()) {
    pendingDifficulty++;
    Serial.print("[DIFF] Pending: ");
    Serial.println(pendingDifficulty);

    if (pendingDifficulty > DIFFICULTY_PRO) {
      pendingDifficulty = 0;
      currentDifficulty = DIFFICULTY_NONE;
      currentConfig = nullptr;
    }

    update_difficulty_leds(pendingDifficulty);
    lastPressTime = now;
    selectingDifficulty = true;
  }
}

static bool start_move_at_index(uint32_t now) {
  if (currentCombo == nullptr || currentMoveIndex >= currentCombo->count) {
    return false;
  }

  const Move& move = currentCombo->moves[currentMoveIndex];
  if (move.type == MOVE_NONE) {
    return false;
  }

  execute_move(move, now);
  moveActive = true;
  return true;
}

static void start_new_combo(uint32_t now) {
  if (currentConfig == nullptr) {
    transition_to(STATE_IDLE, now);
    return;
  }

  Serial.println("[COMBO] New combo started");

  currentCombo = combo_pick_random(currentConfig);
  currentMoveIndex = 0;
  waitingBetweenPunches = false;
  moveActive = false;
  punchPauseStart = 0;

  if (currentCombo == nullptr || currentCombo->count == 0 || !start_move_at_index(now)) {
    transition_to(STATE_COOLDOWN, now);
    return;
  }

  transition_to(STATE_FIGHTING, now);
}

static bool try_start_reaction(uint32_t now) {
  GuardCommand cmd = comms_get_latest_command(now);
  // ===== DEBUG LED: shows if guard command is received =====
if (cmd != GUARD_NONE) {
  digitalWrite(LED_REACTION_PIN, HIGH);
} else {
  digitalWrite(LED_REACTION_PIN, LOW);
}
  Serial.print("[REACT] cmd=");
  Serial.println(cmd);
  if (cmd == GUARD_NONE) return false;

  // --- BUFFER UPDATE ---
  lastCmds[cmdIndex] = cmd;
  cmdIndex = (cmdIndex + 1) % 3;

  // --- STABILITY CHECK ---
  bool stable =
    (lastCmds[0] == cmd && lastCmds[1] == cmd) ||
    (lastCmds[1] == cmd && lastCmds[2] == cmd) ||
    (lastCmds[0] == cmd && lastCmds[2] == cmd);

  if (!stable) return false;

  // --- RATE LIMIT ---
  uint16_t minInterval = 0;

  switch (currentDifficulty) {
    case DIFFICULTY_EASY:     minInterval = 1200; break;
    case DIFFICULTY_NORMAL:   minInterval = 800;  break;
    case DIFFICULTY_ADVANCED: minInterval = 500;  break;
    case DIFFICULTY_PRO:      minInterval = 300;  break;
    default: minInterval = 1000; break;
  }

  if (reactionInterval == 0) {
    reactionInterval = jittered_interval(minInterval);
  }

  if (now - lastReactionTime < reactionInterval) return false;

  // --- PROBABILITY ---
  uint8_t chance = 0;

  switch (currentDifficulty) {
    case DIFFICULTY_EASY:     chance = 40; break;
    case DIFFICULTY_NORMAL:   chance = 60; break;
    case DIFFICULTY_ADVANCED: chance = 80; break;
    case DIFFICULTY_PRO:      chance = 100; break;
    default: chance = 50; break;
  }

  Serial.print("[REACT] chance=");
  Serial.println(chance);

  if (random(0, 100) >= chance) {
    reactionInterval = 0;
    return false;
  }

  // --- COMBO PROTECTION ---
  if (!moveActive && !waitingBetweenPunches) {
    reactionInterval = 0;
    return false;
  }

  // --- GET RESPONSE ---
  bool found = false;
  Move response = reaction_get_response(cmd, &found);
  if (!found) return false;

  // --- EXECUTE ---
  lastReactionTime = now;
  reactionInterval = 0;

  Serial.println("[REACT] TRIGGERED");

  waitingBetweenPunches = false;
  moveActive = false;
  execute_move(response, now);

  transition_to(STATE_REACTING, now);
  return true;
}

static void update_fighting(uint32_t now) {
  if (try_start_reaction(now)) {
    return;
  }

  if (currentConfig == nullptr || currentCombo == nullptr) {
    transition_to(STATE_COOLDOWN, now);
    return;
  }

  if (waitingBetweenPunches) {
    if (now - punchPauseStart >= punchPauseDelayMs) {
      waitingBetweenPunches = false;
      if (!start_move_at_index(now)) {
        transition_to(STATE_COOLDOWN, now);
      }
    }
    return;
  }

  if (moveActive && punch_update(now)) {
    moveActive = false;
    currentMoveIndex++;

    if (currentMoveIndex >= currentCombo->count) {
      transition_to(STATE_COOLDOWN, now);
    } else {
      waitingBetweenPunches = true;
      punchPauseStart = now;
      punchPauseDelayMs = jittered_interval(currentConfig->punchTimeoutMs);
    }
  }

  // Defensive: if neither a move is active nor we are waiting between punches,
  // something has gone wrong. Exit cleanly rather than hanging in FIGHTING.
  if (!waitingBetweenPunches && !moveActive) {
    transition_to(STATE_COOLDOWN, now);
  }
}

static void transition_to(RobotState nextState, uint32_t now) {
  Serial.print("[STATE] -> ");
  Serial.println(nextState);

  currentState = nextState;
  stateEntryTime = now;

  switch (nextState) {
    case STATE_IDLE:
      servo_home_all();
      reset_combo_runtime();
      break;

    case STATE_FIGHTING:
      statusBlinkStart = now;
      statusBlinkOn = true;
      digitalWrite(LED_STATUS_PIN, HIGH);
      break;

    case STATE_REACTING:
      reactionFlashStart = now;
      reactionFlashActive = true;
      statusBlinkStart = now;
      statusBlinkOn = true;
      digitalWrite(LED_STATUS_PIN, HIGH);
      break;

    case STATE_COOLDOWN:
      servo_home_all();
      reset_combo_runtime();
      cooldownDelayMs = (currentConfig == nullptr) ? 0 : jittered_interval(currentConfig->comboTimeoutMs);
      update_difficulty_leds(currentDifficulty);
      break;

    case STATE_READY:
      update_difficulty_leds(currentDifficulty);
      break;

    case STATE_STARTUP:
    default:
      break;
  }
}

void state_init() {
  pinMode(LED_STATUS_PIN, OUTPUT);
  pinMode(LED_REACTION_PIN, OUTPUT);
  pinMode(LED_DIFF_1, OUTPUT);
  pinMode(LED_DIFF_2, OUTPUT);
  pinMode(LED_DIFF_3, OUTPUT);
  pinMode(LED_DIFF_4, OUTPUT);
  pinMode(START_BUTTON_PIN, INPUT_PULLUP);
  digitalWrite(LED_STATUS_PIN, LOW);
  digitalWrite(LED_REACTION_PIN, LOW);
  digitalWrite(LED_DIFF_1, LOW);
  digitalWrite(LED_DIFF_2, LOW);
  digitalWrite(LED_DIFF_3, LOW);
  digitalWrite(LED_DIFF_4, LOW);

  randomSeed(static_cast<uint32_t>(micros()));
  servo_control_init();

  currentState = STATE_STARTUP;
  currentDifficulty = DIFFICULTY_NONE;
  currentConfig = nullptr;
  reset_combo_runtime();
  stateEntryTime = millis();
  readyTimerStart = stateEntryTime;
  readyDelayMs = 0;
}

void state_update(uint32_t now) {
  update_leds(now);

  // START button is a latching hardware switch (INPUT_PULLUP, active LOW).
  // It acts as a continuous run-permission signal, not an event trigger.
  // When OFF: immediately stop everything and stay in IDLE.
  // When ON:  normal operation permitted.
  bool startActive = (digitalRead(START_BUTTON_PIN) == LOW);
 
  if (!startActive) {
    if (currentState != STATE_IDLE) {
      servo_home_all();
      reset_combo_runtime();
      transition_to(STATE_IDLE, now);
    }

    // Reset difficulty selection state
    pendingDifficulty = 0;
    currentDifficulty = DIFFICULTY_NONE;
    currentConfig = nullptr;
    update_difficulty_leds(0);
    selectingDifficulty = false;
    lastPressTime = 0;

    return;
  }

  // MODE button acts as global STOP in all active states
  if (button_mode_pressed()) {
    if (currentState != STATE_IDLE) {
      servo_home_all();
      reset_combo_runtime();
      transition_to(STATE_IDLE, now);

      // Reset difficulty selection state
      pendingDifficulty = 0;
      currentDifficulty = DIFFICULTY_NONE;
      currentConfig = nullptr;
      update_difficulty_leds(0);
      selectingDifficulty = false;
      lastPressTime = 0;

      return;
    }
  }

  // UART-sourced emergency stop still honoured while button is ON
  if (comms_take_emergency_stop()) {
    if (currentState != STATE_IDLE) {
      emergency_stop(now);
    }
    return;
  }

  switch (currentState) {
    case STATE_STARTUP:
      if (now - stateEntryTime >= STARTUP_HOME_MS) {
        transition_to(STATE_IDLE, now);
      }
      break;

    case STATE_IDLE:
      select_difficulty_from_inputs(now);
      break;

    case STATE_READY:
      if (currentConfig == nullptr) {
        transition_to(STATE_IDLE, now);
      } else if (now - readyTimerStart >= readyDelayMs) {
        start_new_combo(now);
      }
      break;

    case STATE_FIGHTING:
      update_fighting(now);
      break;

    case STATE_REACTING:
      if (punch_update(now)) {
        transition_to(STATE_COOLDOWN, now);
      }
      break;

    case STATE_COOLDOWN:
      if (currentConfig == nullptr) {
        transition_to(STATE_IDLE, now);
      } else if (now - stateEntryTime >= cooldownDelayMs) {
        readyTimerStart = now;
        readyDelayMs = 0;
        transition_to(STATE_READY, now);
      }
      break;
  }
}

RobotState state_get_state() {
  return currentState;
}

uint8_t state_get_difficulty() {
  return currentDifficulty;
}
