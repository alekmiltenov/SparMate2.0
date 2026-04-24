#include "comms.h"

#include "config.h"

enum ParseState : uint8_t {
  PARSE_WAIT_START = 0,
  PARSE_TYPE,
  PARSE_DATA,
  PARSE_END
};

static Button btnMode = { MODE_BUTTON_PIN, false, false, 0, false };

static GuardCommand latestCmd = GUARD_NONE;
static uint32_t lastCmdTime = 0;
static uint32_t lastReactionLedTime = 0;

static ParseState parseState = PARSE_WAIT_START;
static uint8_t msgType = 0;
static uint8_t msgData = 0;

static bool emergencyStopRequested = false;
static uint8_t difficultyOverride = DIFFICULTY_NONE;

static void button_init_one(Button& btn, uint32_t now) {
  bool rawPressed = (digitalRead(btn.pin) == LOW);
  btn.lastState = rawPressed;
  btn.currentState = rawPressed;
  btn.lastChangeTime = now;
  btn.pressedEvent = false;
}

static void button_update_one(Button& btn, uint32_t now) {
  bool rawPressed = (digitalRead(btn.pin) == LOW);
  btn.pressedEvent = false;

  if (rawPressed != btn.lastState) {
    btn.lastChangeTime = now;
    btn.lastState = rawPressed;
  }

  if ((now - btn.lastChangeTime) > DEBOUNCE_MS) {
    if (rawPressed && !btn.currentState) {
      btn.pressedEvent = true;
    }
    btn.currentState = rawPressed;
  }
}

static void buttons_update(uint32_t now) {
  button_update_one(btnMode, now);
}

static bool is_guard_data(uint8_t data) {
  return data >= GUARD_LEFT_HEAD && data <= GUARD_RIGHT_BODY;
}

static bool is_difficulty_data(uint8_t data) {
  return data >= DIFFICULTY_EASY && data <= DIFFICULTY_PRO;
}

static void process_frame(uint8_t type, uint8_t data) {
  switch (type) {
    case 0x01:
      if (is_guard_data(data)) {
        GuardCommand cmd = static_cast<GuardCommand>(data);
        Serial.print("[FRAME] guard cmd=");
        Serial.println(cmd);
        latestCmd = cmd;
        lastCmdTime = millis();
        lastReactionLedTime = millis();
      }
      break;

    case 0x02:
      if (is_difficulty_data(data)) {
        difficultyOverride = data;
      }
      break;

    case 0x03:
      emergencyStopRequested = true;
      difficultyOverride = DIFFICULTY_NONE;
      break;

    case 0x04:
      Serial.write(static_cast<uint8_t>(0xBB));
      break;

    default:
      break;
  }
}

static void comms_update_uart() {
  while (Serial1.available()) {
    uint8_t b = static_cast<uint8_t>(Serial1.read());
    Serial.print("[UART RX] byte=");
    Serial.println(b, HEX);

    switch (parseState) {
      case PARSE_WAIT_START:
        if (b == FRAME_START) {
          parseState = PARSE_TYPE;
        }
        break;

      case PARSE_TYPE:
        if (b >= 0x01 && b <= 0x04) {
          msgType = b;
          parseState = PARSE_DATA;
        } else {
          parseState = (b == FRAME_START) ? PARSE_TYPE : PARSE_WAIT_START;
        }
        break;

      case PARSE_DATA:
        msgData = b;
        parseState = PARSE_END;
        break;

      case PARSE_END:
        if (b == FRAME_END) {
          process_frame(msgType, msgData);
          parseState = PARSE_WAIT_START;
        } else {
          parseState = (b == FRAME_START) ? PARSE_TYPE : PARSE_WAIT_START;
        }
        break;
    }
  }
}

void comms_init() {
  pinMode(MODE_BUTTON_PIN, INPUT_PULLUP);
  Serial1.begin(UART_BAUD_RATE, SERIAL_8N1, UART_RX_PIN, UART_TX_PIN);

  uint32_t now = millis();
  button_init_one(btnMode, now);

  parseState = PARSE_WAIT_START;
  emergencyStopRequested = false;
  difficultyOverride = DIFFICULTY_NONE;
}

void comms_update(uint32_t now) {
  comms_update_uart();
  buttons_update(now);
  if (now - lastReactionLedTime < 100) {
    digitalWrite(LED_REACTION_PIN, HIGH);
  } else {
    digitalWrite(LED_REACTION_PIN, LOW);
  }
}

GuardCommand comms_get_latest_command(uint32_t now) {
  if (now - lastCmdTime > 1000) {
    return GUARD_NONE;
  }

  return latestCmd;
}

bool comms_take_emergency_stop() {
  bool requested = emergencyStopRequested;
  emergencyStopRequested = false;
  return requested;
}

uint8_t comms_take_difficulty_override() {
  uint8_t requested = difficultyOverride;
  difficultyOverride = DIFFICULTY_NONE;
  return requested;
}

bool button_mode_pressed() {
  return btnMode.pressedEvent;
}
