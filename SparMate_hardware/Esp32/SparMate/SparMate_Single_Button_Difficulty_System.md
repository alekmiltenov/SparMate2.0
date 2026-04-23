# SparMate 2.0 — Single Button Difficulty System (Full Change Spec)

## 🎯 Goal

Replace the 4 difficulty buttons (Easy, Normal, Advanced, Pro) with **ONE single button** that selects difficulty via **multi-click input**.

* 1 click → EASY
* 2 clicks → NORMAL
* 3 clicks → ADVANCED
* 4 clicks → PRO

The system should:

* Count clicks using existing debounce logic
* Provide LED feedback on every press
* Auto-confirm selection after timeout
* Reset if user exceeds max clicks

---

# ✅ What Stays the Same

* START/STOP button logic (latching switch) → **NO CHANGE**
* Debounce system in `comms.cpp` → **NO CHANGE**
* `pressedEvent` logic → **USED AS-IS**
* State machine architecture → **UNCHANGED**

---

# ❌ What Must Be Removed

## FILE: `comms.cpp`

### REMOVE button definitions:

```cpp
static Button btnEasy;
static Button btnNormal;
static Button btnAdvanced;
static Button btnPro;
```

### REMOVE from `buttons_update()`:

```cpp
button_update_one(btnEasy, now);
button_update_one(btnNormal, now);
button_update_one(btnAdvanced, now);
button_update_one(btnPro, now);
```

### REMOVE from `comms_init()`:

```cpp
pinMode(EASY_BUTTON_PIN, INPUT_PULLUP);
pinMode(NORMAL_BUTTON_PIN, INPUT_PULLUP);
pinMode(ADVANCED_BUTTON_PIN, INPUT_PULLUP);
pinMode(PRO_BUTTON_PIN, INPUT_PULLUP);

button_init_one(...)
```

### REMOVE functions:

```cpp
bool button_easy_pressed();
bool button_normal_pressed();
bool button_advanced_pressed();
bool button_pro_pressed();
```

---

## FILE: `comms.h`

REMOVE:

```cpp
bool button_easy_pressed();
bool button_normal_pressed();
bool button_advanced_pressed();
bool button_pro_pressed();
```

---

# ➕ What Must Be Added

## 1. Add SINGLE button

## FILE: `config.h`

```cpp
#define MODE_BUTTON_PIN 22  // choose appropriate pin
```

---

## FILE: `comms.cpp`

### Add new button:

```cpp
static Button btnMode = { MODE_BUTTON_PIN, false, false, 0, false };
```

### In `comms_init()`:

```cpp
pinMode(MODE_BUTTON_PIN, INPUT_PULLUP);
button_init_one(btnMode, now);
```

### In `buttons_update()`:

```cpp
button_update_one(btnMode, now);
```

### Add function:

```cpp
bool button_mode_pressed() {
  return btnMode.pressedEvent;
}
```

---

## FILE: `comms.h`

Add:

```cpp
bool button_mode_pressed();
```

---

# 🧠 State Machine Changes

## FILE: `state_machine.cpp`

---

## 2. Add NEW variables (top of file)

```cpp
static uint8_t pendingDifficulty = 0;
static uint32_t lastPressTime = 0;
static bool selectingDifficulty = false;
```

---

## 3. Replace difficulty selection logic

### FIND function:

```cpp
select_difficulty_from_inputs()
```

### REMOVE ALL old logic

---

### REPLACE WITH:

```cpp
static void select_difficulty_from_inputs(uint32_t now) {

  // === BUTTON PRESS ===
  if (button_mode_pressed()) {

    pendingDifficulty++;

    // 🔥 RESET IF ABOVE LIMIT
    if (pendingDifficulty > DIFFICULTY_PRO) {
      pendingDifficulty = 1;
    }

    lastPressTime = now;
    selectingDifficulty = true;

    // 💡 LED feedback (instant)
    digitalWrite(LED_DIFFICULTY_PIN, HIGH);

    // trigger blink system (reuse existing)
    difficultyBlinkTogglesRemaining = 2;
    difficultyBlinkLastToggle = now;
  }

  // === TIMEOUT CONFIRMATION ===
  if (selectingDifficulty && (now - lastPressTime >= 2000)) {

    selectingDifficulty = false;

    if (pendingDifficulty != 0) {
      set_difficulty(pendingDifficulty, now);
      pendingDifficulty = 0;
    }
  }
}
```

---

# 💡 LED Feedback System (Improved)

## Goal:

* Blink once per press
* Non-blocking
* Reuse existing system

---

## MODIFY existing LED logic

### FILE: `state_machine.cpp`

Inside:

```cpp
update_leds()
```

---

### ADD handling for manual press flash:

```cpp
// Turn off difficulty LED if it was manually triggered
if (difficultyBlinkTogglesRemaining == 0) {
  digitalWrite(LED_DIFFICULTY_PIN, LOW);
}
```

---

## Result:

* Every press → quick blink
* Final difficulty → full blink sequence already implemented

---

# ⚡ Behavior Summary

### User Flow:

1. Robot is in IDLE (green LED ON)
2. User presses button:

   * LED flashes instantly
   * counter = 1
3. User presses again:

   * LED flashes
   * counter = 2
4. User stops pressing for 2 seconds:

   * difficulty is locked
   * LED blinks N times (existing system)
   * system transitions to READY → FIGHTING

---

# 🔥 Edge Cases (Handled)

## ✅ Over-click reset

* If user presses 5 times:

```cpp
pendingDifficulty = 1;
```

---

## ✅ Bounce protection

Handled by:

```cpp
pressedEvent
```

(no changes needed)

---

## ✅ Holding button

* NO repeated triggers
* Only counts once

---

## ✅ Slow user

* Timeout ensures selection completes

---

# ⚠️ Important Constraints

* DO NOT use `digitalRead()` directly for counting
* ONLY use:

```cpp
button_mode_pressed()
```

* DO NOT add `delay()`
* DO NOT modify debounce logic

---

# 🧪 Testing Checklist

* [ ] 1 press → EASY
* [ ] 2 presses → NORMAL
* [ ] 3 presses → ADVANCED
* [ ] 4 presses → PRO
* [ ] 5 presses → resets to EASY
* [ ] LED flashes every press
* [ ] After 2 sec → difficulty locks
* [ ] No double counting on single press
* [ ] Holding button does NOT increase count
* [ ] System starts fight correctly

---

# ✅ Final Result

You now have:

* Cleaner UI (2 buttons total)
* Robust input system
* No hardware complexity
* No regression in existing architecture

---

**This integrates cleanly with your current system without breaking timing, state machine, or comms layer.**
