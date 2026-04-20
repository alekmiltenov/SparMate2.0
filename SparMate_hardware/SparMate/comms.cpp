#include "comms.h"

#include "config.h"

enum ParseState : uint8_t {
  PARSE_WAIT_START = 0,
  PARSE_TYPE,
  PARSE_DATA,
  PARSE_END
};

static Button btnStart = { START_BUTTON_PIN, false, false, 0, false };
static Button btnEasy = { EASY_BUTTON_PIN, false, false, 0, false };
static Button btnNormal = { NORMAL_BUTTON_PIN, false, false, 0, false };
static Button btnAdvanced = { ADVANCED_BUTTON_PIN, false, false, 0, false };
static Button btnPro = { PRO_BUTTON_PIN, false, false, 0, false };

static GuardCommand cmdQueue[CMD_QUEUE_SIZE];
static uint8_t qHead = 0;
static uint8_t qTail = 0;

static ParseState parseState = PARSE_WAIT_START;
static uint8_t msgType = 0;
static uint8_t msgData = 0;

static bool emergencyStopRequested = false;
static uint8_t difficultyOverride = DIFFICULTY_NONE;

static void queue_clear() {
  qHead = 0;
  qTail = 0;
}

static bool queue_is_full() {
  return ((qTail + 1) % CMD_QUEUE_SIZE) == qHead;
}

static void enqueue(GuardCommand cmd) {
  if (queue_is_full()) {
    return;
  }

  cmdQueue[qTail] = cmd;
  qTail = (qTail + 1) % CMD_QUEUE_SIZE;
}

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
  button_update_one(btnStart, now);
  button_update_one(btnEasy, now);
  button_update_one(btnNormal, now);
  button_update_one(btnAdvanced, now);
  button_update_one(btnPro, now);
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
        enqueue(static_cast<GuardCommand>(data));
      }
      break;

    case 0x02:
      if (is_difficulty_data(data)) {
        difficultyOverride = data;
      }
      break;

    case 0x03:
      emergencyStopRequested = true;
      queue_clear();
      break;

    case 0x04:
      Serial2.write(static_cast<uint8_t>(0xBB));
      break;

    default:
      break;
  }
}

static void comms_update_uart() {
  while (Serial2.available()) {
    uint8_t b = static_cast<uint8_t>(Serial2.read());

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
  pinMode(START_BUTTON_PIN, INPUT_PULLUP);
  pinMode(EASY_BUTTON_PIN, INPUT_PULLUP);
  pinMode(NORMAL_BUTTON_PIN, INPUT_PULLUP);
  pinMode(ADVANCED_BUTTON_PIN, INPUT_PULLUP);
  pinMode(PRO_BUTTON_PIN, INPUT_PULLUP);

  uint32_t now = millis();
  button_init_one(btnStart, now);
  button_init_one(btnEasy, now);
  button_init_one(btnNormal, now);
  button_init_one(btnAdvanced, now);
  button_init_one(btnPro, now);

  queue_clear();
  parseState = PARSE_WAIT_START;
  emergencyStopRequested = false;
  difficultyOverride = DIFFICULTY_NONE;
}

void comms_update(uint32_t now) {
  comms_update_uart();
  buttons_update(now);
}

GuardCommand comms_dequeue_command() {
  if (qHead == qTail) {
    return GUARD_NONE;
  }

  GuardCommand cmd = cmdQueue[qHead];
  qHead = (qHead + 1) % CMD_QUEUE_SIZE;
  return cmd;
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

bool button_start_pressed() {
  return btnStart.pressedEvent;
}

bool button_easy_pressed() {
  return btnEasy.pressedEvent;
}

bool button_normal_pressed() {
  return btnNormal.pressedEvent;
}

bool button_advanced_pressed() {
  return btnAdvanced.pressedEvent;
}

bool button_pro_pressed() {
  return btnPro.pressedEvent;
}
