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

static uint32_t stateEntryTime = 0;
static uint32_t readyTimerStart = 0;
static uint16_t readyDelayMs = 0;
static uint32_t punchPauseStart = 0;

static bool waitingBetweenPunches = false;
static bool moveActive = false;
static bool lastStartActive = false;

static uint32_t statusBlinkStart = 0;
static bool statusBlinkOn = false;
static uint32_t reactionFlashStart = 0;
static bool reactionFlashActive = false;
static uint8_t difficultyBlinkTogglesRemaining = 0;
static uint32_t difficultyBlinkLastToggle = 0;
static bool difficultyLedOn = false;

static void transition_to(RobotState nextState, uint32_t now);

static void schedule_difficulty_blink(uint8_t difficulty, uint32_t now) {
  difficultyBlinkTogglesRemaining = difficulty * 2;
  difficultyBlinkLastToggle = now;
  difficultyLedOn = false;
  digitalWrite(LED_DIFFICULTY_PIN, LOW);
}

static void update_leds(uint32_t now) {
  if (reactionFlashActive && now - reactionFlashStart < LED_REACTION_FLASH_MS) {
    digitalWrite(LED_REACTION_PIN, HIGH);
  } else {
    reactionFlashActive = false;
    digitalWrite(LED_REACTION_PIN, LOW);
  }

  if (difficultyBlinkTogglesRemaining > 0 &&
      now - difficultyBlinkLastToggle >= LED_DIFFICULTY_BLINK_MS) {
    difficultyBlinkLastToggle = now;
    difficultyLedOn = !difficultyLedOn;
    digitalWrite(LED_DIFFICULTY_PIN, difficultyLedOn ? HIGH : LOW);
    difficultyBlinkTogglesRemaining--;
  } else if (difficultyBlinkTogglesRemaining == 0 && difficultyLedOn) {
    difficultyLedOn = false;
    digitalWrite(LED_DIFFICULTY_PIN, LOW);
  }

  if (currentState == STATE_FIGHTING || currentState == STATE_REACTING) {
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
}

static void emergency_stop(uint32_t now) {
  servo_home_all();
  reset_combo_runtime();
  currentDifficulty = DIFFICULTY_NONE;
  currentConfig = nullptr;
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
  readyDelayMs = cfg->comboTimeoutMs;
  schedule_difficulty_blink(difficulty, now);
  transition_to(STATE_READY, now);
}

static void select_difficulty_from_inputs(uint32_t now) {
  uint8_t uartDifficulty = comms_take_difficulty_override();
  if (uartDifficulty != DIFFICULTY_NONE) {
    set_difficulty(uartDifficulty, now);
    return;
  }

  if (button_easy_pressed()) {
    set_difficulty(DIFFICULTY_EASY, now);
    return;
  }

  if (button_normal_pressed()) {
    set_difficulty(DIFFICULTY_NORMAL, now);
    return;
  }

  if (button_advanced_pressed()) {
    set_difficulty(DIFFICULTY_ADVANCED, now);
    return;
  }

  if (button_pro_pressed()) {
    set_difficulty(DIFFICULTY_PRO, now);
    return;
  }
}

static bool start_move_at_index() {
  if (currentCombo == nullptr || currentMoveIndex >= currentCombo->count) {
    return false;
  }

  const Move& move = currentCombo->moves[currentMoveIndex];
  if (move.type == MOVE_NONE) {
    return false;
  }

  execute_move(move);
  moveActive = true;
  return true;
}

static void start_new_combo(uint32_t now) {
  if (currentConfig == nullptr) {
    transition_to(STATE_IDLE, now);
    return;
  }

  currentCombo = combo_pick_random(currentConfig);
  currentMoveIndex = 0;
  waitingBetweenPunches = false;
  moveActive = false;
  punchPauseStart = 0;

  if (currentCombo == nullptr || currentCombo->count == 0 || !start_move_at_index()) {
    transition_to(STATE_COOLDOWN, now);
    return;
  }

  transition_to(STATE_FIGHTING, now);
}

static bool try_start_reaction(uint32_t now) {
  GuardCommand cmd = comms_dequeue_command();
  if (cmd == GUARD_NONE) {
    return false;
  }

  bool found = false;
  Move response = reaction_get_response(cmd, &found);
  if (!found) {
    return false;
  }

  servo_home_all();
  waitingBetweenPunches = false;
  moveActive = false;
  execute_move(response);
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
    if (now - punchPauseStart >= currentConfig->punchTimeoutMs) {
      waitingBetweenPunches = false;
      if (!start_move_at_index()) {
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
    }
  }

  // Defensive: if neither a move is active nor we are waiting between punches,
  // something has gone wrong. Exit cleanly rather than hanging in FIGHTING.
  if (!waitingBetweenPunches && !moveActive) {
    transition_to(STATE_COOLDOWN, now);
  }
}

static void transition_to(RobotState nextState, uint32_t now) {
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
      break;

    case STATE_READY:
    case STATE_STARTUP:
    default:
      break;
  }
}

void state_init() {
  pinMode(LED_STATUS_PIN, OUTPUT);
  pinMode(LED_REACTION_PIN, OUTPUT);
  pinMode(LED_DIFFICULTY_PIN, OUTPUT);
  pinMode(START_BUTTON_PIN, INPUT_PULLUP);
  digitalWrite(LED_STATUS_PIN, LOW);
  digitalWrite(LED_REACTION_PIN, LOW);
  digitalWrite(LED_DIFFICULTY_PIN, LOW);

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
  lastStartActive = startActive;
  if (!startActive) {
    if (currentState != STATE_IDLE) {
      servo_home_all();
      reset_combo_runtime();
      transition_to(STATE_IDLE, now);
    }
    return;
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
      } else if (now - stateEntryTime >= currentConfig->comboTimeoutMs) {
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
