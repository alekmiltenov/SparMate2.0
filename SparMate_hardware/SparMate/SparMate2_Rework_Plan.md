# SparMate 2.0 — Full Rework Plan
### Senior Embedded Systems Engineering Document

---

## 1. Target Architecture

The reworked system is split into three independent layers. Each layer has a single responsibility and communicates through well-defined interfaces — not shared globals.

```
┌────────────────────────────────────────────────────────┐
│                    ESP32-S3 MAIN CORE                  │
│                                                        │
│  ┌──────────────┐  ┌──────────────┐  ┌──────────────┐  │
│  │ COMMS LAYER  │  │ DECISION     │  │ CONTROL      │  │
│  │              │  │ LAYER        │  │ LAYER        │  │
│  │ - UART read  │→ │ - State      │→ │ - Servo      │  │
│  │ - Button     │  │   machine    │  │   timing     │  │
│  │   polling    │  │ - Combo      │  │ - Punch      │  │
│  │ - Command    │  │   selector   │  │   execution  │  │
│  │   queue      │  │ - Reaction   │  │ - Feint      │  │
│  │              │  │   injector   │  │   execution  │  │
│  └──────────────┘  └──────────────┘  └──────────────┘  │
└────────────────────────────────────────────────────────┘
         ↑ UART (wired)
┌─────────────────────┐
│   Raspberry Pi 4    │
│   CNN Guard Model   │
│   - Detects openings│
│   - Sends commands  │
└─────────────────────┘
```

**File layout:**
```
SparMate/
├── SparMate.ino          ← main loop only, ~30 lines
├── config.h              ← all pins, timeouts, tuning constants
├── types.h               ← enums and structs shared across files
├── servo_control.h/.cpp  ← punch(), feint(), home(), servo init
├── combo_engine.h/.cpp   ← combo tables, combo selection, move iteration
├── state_machine.h/.cpp  ← all state logic, transitions
├── comms.h/.cpp          ← UART read, button polling, command queue
└── reaction.h/.cpp       ← guard-opening response logic
```

---

## 2. State Machine Design

### States

```
STARTUP → IDLE → READY → FIGHTING ←→ REACTING
                    ↑         ↓
                    └── COOLDOWN
```

| State | Meaning | Entry Condition | Exit Condition |
|---|---|---|---|
| `STARTUP` | Servos homing, self-test | Power on | Homing complete |
| `IDLE` | Waiting, no difficulty set | Start pressed OR boot | Difficulty selected |
| `READY` | Difficulty set, waiting for next combo | After cooldown / IDLE | `COMBO_TIMEOUT` elapsed |
| `FIGHTING` | Executing a combo move-by-move | Entered from READY | Combo finished OR interrupted |
| `REACTING` | Executing a CNN-triggered counter-punch | Guard command received | Counter-punch complete |
| `COOLDOWN` | Rest between combos | Combo or reaction ends | `COMBO_TIMEOUT` elapsed |

### Transition Rules

```
STARTUP   → IDLE       : always, after homing
IDLE      → READY      : difficulty button pressed
IDLE      → IDLE       : start/stop while already idle (no-op)
READY     → FIGHTING   : comboTimer elapsed
READY     → IDLE       : start/stop pressed
FIGHTING  → COOLDOWN   : combo finished all moves
FIGHTING  → REACTING   : guard command received (immediate interrupt)
REACTING  → COOLDOWN   : counter-punch complete
COOLDOWN  → READY      : cooldownTimer elapsed
COOLDOWN  → IDLE       : start/stop pressed
Any       → IDLE       : start/stop pressed (emergency stop)
```

### How `loop()` should look

```cpp
// SparMate.ino — the ENTIRE main file
#include "config.h"
#include "comms.h"
#include "state_machine.h"

void setup() {
  Serial.begin(115200);   // debug
  Serial2.begin(115200);  // Raspberry Pi UART
  comms_init();
  state_init();
}

void loop() {
  uint32_t now = millis();
  comms_update(now);      // read UART + buttons → fill command queue
  state_update(now);      // consume queue, advance state machine
  // Nothing else. No delays. Ever.
}
```

This is the complete main file. All logic lives in the modules.

---

## 3. Timing & Non-Blocking Design

### The Rule
**`delay()` is banned.** Every timed action uses `millis()` with a stored timestamp and a state enum.

### Non-Blocking Punch Execution

```cpp
// servo_control.h
enum PunchPhase {
  PUNCH_IDLE,
  PUNCH_STRIKING,   // servo moving to 90°
  PUNCH_HOLDING,    // at full extension, waiting
  PUNCH_RETURNING   // returning to home
};

struct ActivePunch {
  Servo*     servo;
  uint8_t    homeAngle;   // 170 for right, 10 for left
  PunchPhase phase;
  uint32_t   phaseStart;
  bool       isFeint;
};
```

```cpp
// servo_control.cpp
static ActivePunch activePunch = { nullptr, 0, PUNCH_IDLE, 0, false };

// Call this to START a punch (non-blocking, returns immediately)
void punch_start(Servo* s, uint8_t homeAngle, bool feint) {
  activePunch.servo     = s;
  activePunch.homeAngle = homeAngle;
  activePunch.phase     = PUNCH_STRIKING;
  activePunch.phaseStart = millis();
  activePunch.isFeint   = feint;
  s->write(feint ? 130 : 90);  // feint = partial extension
}

// Call every loop iteration — advances the punch state machine
// Returns true when the punch is complete
bool punch_update(uint32_t now) {
  if (activePunch.phase == PUNCH_IDLE) return true;

  uint16_t holdDuration = activePunch.isFeint ? 100 : 300;
  uint32_t elapsed = now - activePunch.phaseStart;

  switch (activePunch.phase) {
    case PUNCH_STRIKING:
      // Servo physically moves ~80ms — then we hold
      if (elapsed >= 80) {
        activePunch.phase     = PUNCH_HOLDING;
        activePunch.phaseStart = now;
      }
      break;

    case PUNCH_HOLDING:
      if (elapsed >= holdDuration) {
        activePunch.servo->write(activePunch.homeAngle);
        activePunch.phase     = PUNCH_RETURNING;
        activePunch.phaseStart = now;
      }
      break;

    case PUNCH_RETURNING:
      if (elapsed >= 100) {  // return travel time
        activePunch.phase = PUNCH_IDLE;
        return true;          // ← punch complete
      }
      break;

    default: break;
  }
  return false;
}

bool punch_is_idle() {
  return activePunch.phase == PUNCH_IDLE;
}
```

Key insight: `punch_start()` fires instantly and returns. `punch_update()` is called every loop and advances the timing — the servo does its thing, buttons keep working, serial keeps reading.

### Non-Blocking Combo Timing

```cpp
// state_machine.cpp
static uint32_t punchPauseStart = 0;
static bool     waitingBetweenPunches = false;

// Inside FIGHTING state handler:
case STATE_FIGHTING:
  if (waitingBetweenPunches) {
    if (now - punchPauseStart >= cfg.punchTimeout) {
      waitingBetweenPunches = false;
      advance_to_next_move();  // fire next punch
    }
    // While waiting: buttons and UART still read on every tick
    break;
  }

  if (punch_update(now)) {             // punch physically complete?
    punchPauseStart      = now;
    waitingBetweenPunches = true;      // start inter-punch gap
  }
  break;
```

---

## 4. Punch & Combo System Redesign

### Move Type — Distinguish Feint from Punch

The root of the old bug was that `JAB_F` and `JAB` pointed to the same address. Fix this with a typed struct:

```cpp
// types.h
enum MoveType : uint8_t {
  MOVE_NONE   = 0,
  MOVE_PUNCH  = 1,
  MOVE_FEINT  = 2
};

enum PunchId : uint8_t {
  PUNCH_NONE         = 0,
  PUNCH_JAB          = 1,
  PUNCH_CROSS        = 2,
  PUNCH_LEFT_HOOK    = 3,
  PUNCH_RIGHT_HOOK   = 4,
  PUNCH_LEFT_UPPER   = 5,
  PUNCH_RIGHT_UPPER  = 6
};

struct Move {
  PunchId  id;
  MoveType type;
};

// Convenience constructors
constexpr Move Jab()           { return { PUNCH_JAB,        MOVE_PUNCH }; }
constexpr Move Cross()         { return { PUNCH_CROSS,       MOVE_PUNCH }; }
constexpr Move LeftHook()      { return { PUNCH_LEFT_HOOK,   MOVE_PUNCH }; }
constexpr Move RightHook()     { return { PUNCH_RIGHT_HOOK,  MOVE_PUNCH }; }
constexpr Move LeftUpper()     { return { PUNCH_LEFT_UPPER,  MOVE_PUNCH }; }
constexpr Move RightUpper()    { return { PUNCH_RIGHT_UPPER, MOVE_PUNCH }; }
constexpr Move JabFeint()      { return { PUNCH_JAB,        MOVE_FEINT }; }
constexpr Move CrossFeint()    { return { PUNCH_CROSS,      MOVE_FEINT }; }
constexpr Move END()           { return { PUNCH_NONE,       MOVE_NONE  }; }
```

### Combo Storage — Safe, Bounded, Clear

```cpp
// combo_engine.h
#define MAX_MOVES  6
#define MAX_COMBOS 6

struct Combo {
  Move    moves[MAX_MOVES];
  uint8_t count;   // actual number of moves, no BLANK scanning needed
};

struct DifficultyConfig {
  const Combo* combos;
  uint8_t      comboCount;
  uint16_t     punchTimeoutMs;
  uint16_t     comboTimeoutMs;
};
```

```cpp
// combo_engine.cpp
static const Combo EASY_COMBOS[] = {
  { { Jab(), Cross(),    END() },                        2 },
  { { Jab(), Jab(),      END() },                        2 },
  { { Jab(), Jab(),      Cross(),  END() },               3 },
  { { Jab(), Cross(),    Jab(),    END() },               3 },
  { { Jab(), Cross(),    LeftHook(), END() },             3 },
  { { Jab(), RightHook(),Jab(), RightUpper(), END() },   4 },
};

static const Combo NORMAL_COMBOS[] = {
  { { Jab(), Cross(),    Jab(),      END() },                      3 },
  { { Jab(), Jab(),      Cross(),    LeftHook(), END() },           4 },
  { { Jab(), RightHook(),LeftHook(), RightUpper(), END() },        4 },
  { { Jab(), Cross(),    LeftHook(), RightHook(), END() },         4 },
  { { Jab(), Cross(),    JabFeint(), LeftHook(),  RightHook(), END() }, 5 },
  { { Jab(), Cross(),    LeftHook(), RightHook(), LeftHook(), END() }, 5 },
};

static const Combo ADVANCED_COMBOS[] = {
  { { LeftHook(), Cross(),    Jab(),       LeftHook(), END() },    4 },
  { { RightHook(),LeftHook(), Cross(),     Jab(),      END() },    4 },
  { { Jab(),      JabFeint(), Cross(),     LeftHook(), RightUpper(), END() }, 5 },
};

static const Combo PRO_COMBOS[] = {
  { { Jab(), Cross(), LeftHook(), RightHook(), LeftUpper(), RightUpper() }, 6 },
  { { Jab(), CrossFeint(), Cross(), LeftHook(), RightUpper(), END() },  5 },
  { { RightHook(), LeftHook(), Cross(), Jab(), LeftUpper(), END() },    5 },
};

// Config table — index 0 unused (DIFFICULTY is 1-based)
static const DifficultyConfig DIFFICULTY_TABLE[] = {
  { nullptr,        0, 0,    0    },  // [0] unused
  { EASY_COMBOS,    6, 3000, 5000 },  // [1] EASY
  { NORMAL_COMBOS,  6, 2000, 4000 },  // [2] NORMAL
  { ADVANCED_COMBOS,3,  800, 2500 },  // [3] ADVANCED
  { PRO_COMBOS,     3,  450, 1250 },  // [4] PRO
};

const DifficultyConfig* combo_get_config(uint8_t difficulty) {
  if (difficulty < 1 || difficulty > 4) return nullptr;
  return &DIFFICULTY_TABLE[difficulty];
}

const Combo* combo_pick_random(const DifficultyConfig* cfg) {
  uint8_t idx = random(0, cfg->comboCount);  // safe: bounded by actual count
  return &cfg->combos[idx];
}
```

### Executing a Move

```cpp
// servo_control.cpp
// Maps PunchId to the right servo and home angle
void execute_move(const Move& mv) {
  if (mv.type == MOVE_NONE) return;

  Servo*  s;
  uint8_t home;

  switch (mv.id) {
    case PUNCH_JAB:         s = &servoJab;        home = 170; break;
    case PUNCH_CROSS:       s = &servoCross;      home =  10; break;
    case PUNCH_LEFT_HOOK:   s = &servoLeftHook;   home =  10; break;
    case PUNCH_RIGHT_HOOK:  s = &servoRightHook;  home = 170; break;
    case PUNCH_LEFT_UPPER:  s = &servoLeftUpper;  home =  10; break;
    case PUNCH_RIGHT_UPPER: s = &servoRightUpper; home = 170; break;
    default: return;
  }

  bool feint = (mv.type == MOVE_FEINT);
  punch_start(s, home, feint);
}
```

No pointer tricks, no macro aliasing, no ambiguity.

---

## 5. Reaction System (CNN-Ready)

### Guard Command Enum

```cpp
// types.h
enum GuardCommand : uint8_t {
  GUARD_NONE         = 0,
  GUARD_LEFT_HEAD    = 1,   // left head exposed → throw RIGHT_UPPER
  GUARD_RIGHT_HEAD   = 2,   // right head exposed → throw LEFT_UPPER
  GUARD_LEFT_BODY    = 3,   // left body exposed → throw LEFT_HOOK
  GUARD_RIGHT_BODY   = 4,   // right body exposed → throw RIGHT_HOOK
  GUARD_PING         = 99,  // heartbeat / test
};
```

### Reaction Map

```cpp
// reaction.cpp
struct ReactionRule {
  GuardCommand command;
  Move         response;
};

static const ReactionRule REACTION_MAP[] = {
  { GUARD_LEFT_HEAD,   RightUpper() },
  { GUARD_RIGHT_HEAD,  LeftUpper()  },
  { GUARD_LEFT_BODY,   LeftHook()   },
  { GUARD_RIGHT_BODY,  RightHook()  },
};

const Move* reaction_get_response(GuardCommand cmd) {
  for (auto& rule : REACTION_MAP) {
    if (rule.command == cmd) return &rule.response;
  }
  return nullptr;
}
```

### How Reactions Interrupt Combos

The state machine checks the command queue **before** checking combo progression. This means a guard command always gets priority:

```cpp
// state_machine.cpp — inside state_update()
case STATE_FIGHTING:
  // CHECK REACTION FIRST — highest priority
  GuardCommand cmd = comms_dequeue_command();
  if (cmd != GUARD_NONE) {
    const Move* resp = reaction_get_response(cmd);
    if (resp) {
      currentReactionMove = *resp;
      transition_to(STATE_REACTING);
      break;
    }
  }

  // Normal combo progression below...
  if (punch_update(now)) {
    // move complete, advance combo
  }
  break;

case STATE_REACTING:
  // No queue check here — finish the counter-punch first
  if (punch_update(now)) {
    transition_to(STATE_COOLDOWN);  // or resume combo
  }
  break;
```

When the CNN eventually provides continuous commands, the queue absorbs bursts and the state machine processes them one at a time in order.

---

## 6. Communication Protocol (ESP32 ↔ Raspberry Pi)

### Physical Layer
- **UART2 on ESP32-S3** (pins configurable, default GPIO17=TX, GPIO18=RX)
- **Wired only** — 3.3V logic level, direct connection or level shifter if needed
- **Baud rate: 115200** — fast enough, reliable at short cable lengths

### Message Format

Use a minimal framed packet — not raw single bytes. Single-byte protocols break on noise and give you zero diagnostic ability.

```
┌─────────┬─────────────┬────────┬──────────┐
│  START  │  MSG_TYPE   │  DATA  │  END     │
│  0xAA   │  1 byte     │ 1 byte │  0x55    │
└─────────┴─────────────┴────────┴──────────┘
  Total: 4 bytes per message
```

| Byte | Value | Meaning |
|---|---|---|
| `0xAA` | fixed | Frame start marker |
| `MSG_TYPE` | `0x01` | Guard command |
| `MSG_TYPE` | `0x02` | Difficulty override (future) |
| `MSG_TYPE` | `0x03` | Emergency stop |
| `MSG_TYPE` | `0x04` | Ping / heartbeat |
| `DATA` | `1-4` | Guard zone (for type 0x01) |
| `DATA` | `0` | Used for types with no payload |
| `0x55` | fixed | Frame end marker |

**Example packets:**
```
AA 01 01 55  →  GUARD_LEFT_HEAD open
AA 01 03 55  →  GUARD_LEFT_BODY open
AA 03 00 55  →  Emergency stop
AA 04 00 55  →  Ping
```

### UART Parser (Non-Blocking)

```cpp
// comms.cpp
#define CMD_QUEUE_SIZE  8
#define FRAME_START     0xAA
#define FRAME_END       0x55

static GuardCommand cmdQueue[CMD_QUEUE_SIZE];
static uint8_t      qHead = 0;
static uint8_t      qTail = 0;

enum ParseState { PARSE_WAIT_START, PARSE_TYPE, PARSE_DATA, PARSE_END };
static ParseState parseState = PARSE_WAIT_START;
static uint8_t    msgType    = 0;
static uint8_t    msgData    = 0;

static void enqueue(GuardCommand cmd) {
  uint8_t next = (qTail + 1) % CMD_QUEUE_SIZE;
  if (next == qHead) return;  // queue full — drop oldest? log warning.
  cmdQueue[qTail] = cmd;
  qTail = next;
}

GuardCommand comms_dequeue_command() {
  if (qHead == qTail) return GUARD_NONE;
  GuardCommand cmd = cmdQueue[qHead];
  qHead = (qHead + 1) % CMD_QUEUE_SIZE;
  return cmd;
}

void comms_update(uint32_t now) {
  // --- UART parsing ---
  while (Serial2.available()) {
    uint8_t b = Serial2.read();

    switch (parseState) {
      case PARSE_WAIT_START:
        if (b == FRAME_START) parseState = PARSE_TYPE;
        break;

      case PARSE_TYPE:
        msgType    = b;
        parseState = PARSE_DATA;
        break;

      case PARSE_DATA:
        msgData    = b;
        parseState = PARSE_END;
        break;

      case PARSE_END:
        if (b == FRAME_END) {
          // Valid frame — dispatch
          if (msgType == 0x01) {
            enqueue((GuardCommand)msgData);
          } else if (msgType == 0x03) {
            enqueue((GuardCommand)255);  // emergency stop sentinel
          } else if (msgType == 0x04) {
            Serial2.write(0xBB);  // pong
          }
        }
        // If b != FRAME_END: corrupted frame, silently discard
        parseState = PARSE_WAIT_START;
        break;
    }
  }

  // --- Button polling (see Section 7) ---
  buttons_update(now);
}
```

**Why this is robust:**
- A single corrupted byte forces a re-sync at the next `0xAA` start marker
- The queue absorbs bursts — if CNN fires 3 commands in quick succession, all 3 are stored
- No blocking reads — `while(Serial2.available())` drains only what's already in the buffer

### Raspberry Pi Side (Python example)
```python
import serial, struct, time

ser = serial.Serial('/dev/serial0', 115200, timeout=0)

GUARD_LEFT_HEAD  = 1
GUARD_RIGHT_HEAD = 2
GUARD_LEFT_BODY  = 3
GUARD_RIGHT_BODY = 4

def send_guard(zone):
    pkt = bytes([0xAA, 0x01, zone, 0x55])
    ser.write(pkt)

def send_ping():
    ser.write(bytes([0xAA, 0x04, 0x00, 0x55]))

# CNN detection loop (simplified)
while True:
    opening = cnn_model.detect(camera.frame())  # returns zone int or None
    if opening:
        send_guard(opening)
    time.sleep(0.05)   # 20Hz detection loop
```

---

## 7. Button & UX Handling

### Edge-Detection Debounce — No delay()

```cpp
// comms.h
struct Button {
  uint8_t  pin;
  bool     lastState;
  bool     currentState;
  uint32_t lastChangeTime;
  bool     pressedEvent;   // true for exactly ONE loop after press
};

#define DEBOUNCE_MS 50
```

```cpp
// comms.cpp
static void button_update_one(Button& btn, uint32_t now) {
  bool raw = (digitalRead(btn.pin) == LOW);
  btn.pressedEvent = false;

  if (raw != btn.lastState) {
    btn.lastChangeTime = now;
    btn.lastState = raw;
  }

  if ((now - btn.lastChangeTime) > DEBOUNCE_MS) {
    if (raw && !btn.currentState) {
      btn.pressedEvent = true;   // rising edge detected
    }
    btn.currentState = raw;
  }
}

static Button btnStart    = { START_BUTTON_PIN };
static Button btnEasy     = { EASY_BUTTON_PIN };
static Button btnNormal   = { NORMAL_BUTTON_PIN };
static Button btnAdvanced = { ADVANCED_BUTTON_PIN };
static Button btnPro      = { PRO_BUTTON_PIN };

void buttons_update(uint32_t now) {
  button_update_one(btnStart,    now);
  button_update_one(btnEasy,     now);
  button_update_one(btnNormal,   now);
  button_update_one(btnAdvanced, now);
  button_update_one(btnPro,      now);
}

// Consumed by state machine
bool button_start_pressed()    { return btnStart.pressedEvent;    }
bool button_easy_pressed()     { return btnEasy.pressedEvent;     }
bool button_normal_pressed()   { return btnNormal.pressedEvent;   }
bool button_advanced_pressed() { return btnAdvanced.pressedEvent; }
bool button_pro_pressed()      { return btnPro.pressedEvent;      }
```

`pressedEvent` is `true` for exactly one `loop()` iteration after a clean button press. No missed presses, no held-button repeats, zero blocking.

### State Machine Consuming Buttons

```cpp
// state_machine.cpp
case STATE_IDLE:
  if (button_easy_pressed())     set_difficulty(1);
  if (button_normal_pressed())   set_difficulty(2);
  if (button_advanced_pressed()) set_difficulty(3);
  if (button_pro_pressed())      set_difficulty(4);
  break;

case STATE_FIGHTING:
case STATE_COOLDOWN:
  if (button_start_pressed()) {
    servo_home_all();
    transition_to(STATE_IDLE);
  }
  break;
```

Start/stop is an **emergency stop** in any active state — it homes all servos and returns to IDLE immediately.

---

## 8. Step-by-Step Refactor Plan

### Step 1 — Remove (do first, no new bugs introduced)

1. Delete the entire WiFi block from `setup()` — `WiFi.begin()`, the blocking `while()`, `#include <WiFi.h>`, `#include <HTTPClient.h>`, `sendData()`, and the credential strings.
2. Delete `feint()` entirely — it doesn't compile and isn't used.
3. Remove the `JAB_F / CROSS_F` etc. macros from `Combos.h` — they are aliases with no purpose.
4. Remove `interruptCombo` global — replace with state machine transition.
5. Set `running = false` at startup (was `true` — boot-fires combos).

**After Step 1:** Code compiles, runs combos, no WiFi hang. ADVANCED still crashes (bounds bug not fixed yet).

---

### Step 2 — Rewrite core (one module at a time)

**2a. Fix the crash first (30 minutes)**

In the existing code, before full rewrite:
```cpp
// In fight(), replace:
int combo = random(0, 5);

// With (per difficulty):
int maxCombos[] = {0, 6, 6, 3, 3};  // index 0 unused
int combo = random(0, maxCombos[DIFFICULTY]);
```

Now it can't overrun. Demo is no longer crash-prone.

**2b. Create `config.h` (1 hour)**
Move all `#define` constants there. Separate pin definitions from timeout values.

**2c. Create `types.h` + redesign `Combos.h` (2 hours)**
Implement `Move`, `Combo`, `DifficultyConfig` structs. Rewrite combo tables using the typed approach from Section 4. Delete the `Servo*` array tables.

**2d. Rewrite `servo_control.cpp` (2 hours)**
Implement `punch_start()` / `punch_update()` non-blocking pair. Test each servo in isolation before integrating.

**2e. Implement `comms.cpp` (2 hours)**
Add UART2 parser, button edge detection. Test by sending manual bytes from Pi with a terminal.

**2f. Implement `state_machine.cpp` (3 hours)**
This is the hardest part. Build states one at a time:
1. `IDLE ↔ READY` with buttons — verify on bench
2. Add `FIGHTING` with non-blocking combo execution
3. Add `COOLDOWN` with timer
4. Add `REACTING` with guard command injection

---

### Step 3 — Test Protocol

| Test | How | Pass Condition |
|---|---|---|
| Servo homing | Power cycle, observe physical position | All arms at home within 1s |
| Button debounce | Press each button rapidly 10 times | State changes exactly N times |
| Combo bounds | Force ADVANCED difficulty, run 20 combos | No crash, no stuck servo |
| Emergency stop | Press stop mid-combo | Servos home within 300ms |
| UART command | Send `AA 01 01 55` from Pi terminal | Right uppercut fires immediately |
| UART noise | Send random bytes | No spurious servo movement |
| Burst commands | Send 5 guard commands in 100ms | All queued, executed in order |
| Long run | Let system run 30 minutes | No freeze, no memory growth |
| UART disconnect | Unplug Pi mid-session | Robot continues combos, no crash |

---

## 9. Minimal Working Version (MVP)

This is demo-ready without CNN. It should be stable before any Pi integration begins.

**MVP feature set:**
- ✅ Non-blocking combo execution (all 4 difficulties)
- ✅ Buttons fully responsive during combos and cooldowns
- ✅ UART command processing (manual trigger from Pi terminal)
- ✅ Emergency stop at any time
- ✅ LED status indicators (no display needed)
- ✅ Startup servo homing sequence

**LED status (3 LEDs, cheap and clear):**

| LED | Color | Meaning |
|---|---|---|
| STATUS | Green solid | IDLE / READY |
| STATUS | Green blink | FIGHTING |
| STATUS | Red solid | Stopped |
| REACTION | Blue flash | Guard command received |
| DIFFICULTY | 4-state | Blink 1-4× for difficulty level |

```cpp
// Simple LED feedback (add to state transitions)
#define LED_STATUS   25
#define LED_REACTION 26

void led_set_fighting() { digitalWrite(LED_STATUS, HIGH); }  // solid green
void led_flash_reaction() {
  digitalWrite(LED_REACTION, HIGH);
  // Non-blocking flash using millis(), not delay()
}
```

**What MVP explicitly does NOT include:**
- CNN model integration (Pi just sends commands manually)
- Multiple simultaneous servo movements
- Any wireless communication
- Display / screen output

---

## 10. Code Examples

### 10a. Complete main loop

```cpp
// SparMate.ino
#include "config.h"
#include "comms.h"
#include "state_machine.h"

void setup() {
  Serial.begin(115200);
  Serial2.begin(115200, SERIAL_8N1, RX2_PIN, TX2_PIN);

  comms_init();    // init buttons, UART parser
  state_init();    // home servos, enter STARTUP state
}

void loop() {
  uint32_t now = millis();
  comms_update(now);    // ← reads UART + buttons every single tick
  state_update(now);    // ← advances state machine every single tick
}
```

### 10b. Non-blocking punch execution (complete flow)

```cpp
// How a single punch flows through the system:

// 1. State machine decides to fire a punch:
void start_current_move() {
  const Move& mv = currentCombo->moves[currentMoveIndex];
  execute_move(mv);   // calls punch_start() internally — returns immediately
}

// 2. Every loop tick, state machine checks if punch is done:
case STATE_FIGHTING:
  if (punch_update(now)) {             // non-blocking — checks timers
    currentMoveIndex++;

    if (currentMoveIndex >= currentCombo->count) {
      // Combo finished
      transition_to(STATE_COOLDOWN);
    } else {
      // More moves — wait PUNCH_TIMEOUT before next
      punchPauseStart      = now;
      waitingBetweenPunches = true;
    }
  }
  break;

// 3. punch_update() internals (from Section 3):
bool punch_update(uint32_t now) {
  if (activePunch.phase == PUNCH_IDLE) return true;
  uint32_t elapsed = now - activePunch.phaseStart;
  uint16_t holdMs  = activePunch.isFeint ? 100 : 300;

  switch (activePunch.phase) {
    case PUNCH_STRIKING:
      if (elapsed >= 80) {
        activePunch.phase = PUNCH_HOLDING;
        activePunch.phaseStart = now;
      }
      return false;

    case PUNCH_HOLDING:
      if (elapsed >= holdMs) {
        activePunch.servo->write(activePunch.homeAngle);
        activePunch.phase = PUNCH_RETURNING;
        activePunch.phaseStart = now;
      }
      return false;

    case PUNCH_RETURNING:
      if (elapsed >= 100) {
        activePunch.phase = PUNCH_IDLE;
        return true;           // PUNCH COMPLETE
      }
      return false;

    default:
      return true;
  }
}
```

### 10c. Full serial command handler

```cpp
// Complete UART frame processor — handles noise, framing, queuing
void comms_update_uart() {
  while (Serial2.available()) {
    uint8_t b = Serial2.read();

    switch (parseState) {
      case PARSE_WAIT_START:
        // Only 0xAA advances the state — everything else is noise
        if (b == FRAME_START) parseState = PARSE_TYPE;
        break;

      case PARSE_TYPE:
        if (b >= 0x01 && b <= 0x05) {   // valid message types only
          msgType    = b;
          parseState = PARSE_DATA;
        } else {
          parseState = PARSE_WAIT_START;  // invalid type → resync
        }
        break;

      case PARSE_DATA:
        msgData    = b;
        parseState = PARSE_END;
        break;

      case PARSE_END:
        if (b == FRAME_END) {
          process_frame(msgType, msgData);  // valid frame
        }
        // corrupted or not — always reset to waiting for next start
        parseState = PARSE_WAIT_START;
        break;
    }
  }
}

static void process_frame(uint8_t type, uint8_t data) {
  switch (type) {
    case 0x01:  // Guard command
      if (data >= 1 && data <= 4) {
        enqueue((GuardCommand)data);
        Serial.print("[COMMS] Guard command queued: ");
        Serial.println(data);
      }
      break;

    case 0x03:  // Emergency stop
      state_emergency_stop();  // direct call, bypasses queue
      break;

    case 0x04:  // Ping — reply immediately
      Serial2.write(0xBB);
      break;

    default:
      Serial.println("[COMMS] Unknown message type, ignored");
      break;
  }
}
```

### 10d. Reaction trigger in state machine

```cpp
// This runs EVERY loop tick inside STATE_FIGHTING:
static void fighting_check_reactions(uint32_t now) {
  GuardCommand cmd = comms_dequeue_command();

  if (cmd == GUARD_NONE) return;

  const Move* response = reaction_get_response(cmd);
  if (!response) return;

  // Interrupt the combo — save position for optional resume
  savedMoveIndex   = currentMoveIndex;
  savedCombo       = currentCombo;
  currentReaction  = *response;

  Serial.print("[REACT] Interrupting combo for guard command: ");
  Serial.println((int)cmd);

  execute_move(currentReaction);   // fire counter-punch immediately
  transition_to(STATE_REACTING);
}

// STATE_REACTING handler:
case STATE_REACTING:
  if (punch_update(now)) {
    // Counter-punch done
    // Option A: Go to cooldown (simpler)
    transition_to(STATE_COOLDOWN);

    // Option B: Resume combo from where it was interrupted
    // currentMoveIndex = savedMoveIndex;
    // currentCombo     = savedCombo;
    // transition_to(STATE_FIGHTING);
  }
  break;
```

---

## Summary Checklist

Before any live demo, verify all of these:

- [ ] No `delay()` calls anywhere (search the whole project)
- [ ] No WiFi code anywhere
- [ ] `random(0, N)` bounded by actual array size for every difficulty
- [ ] `feint()` either compiles and works, or is removed
- [ ] UART parser resets correctly on noise (test with garbage bytes)
- [ ] Emergency stop homes all servos immediately
- [ ] System starts in `IDLE` state (servos stationary until button pressed)
- [ ] 30-minute continuous run test passes without freeze
- [ ] UART disconnect from Pi does not crash ESP32
- [ ] All button presses work during active combos

---
*SparMate 2.0 Rework Plan — Engineering Document v1.0*
