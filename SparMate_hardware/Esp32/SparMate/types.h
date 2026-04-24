#ifndef TYPES_H
#define TYPES_H

#include <Arduino.h>

enum RobotState : uint8_t {
  STATE_STARTUP = 0,
  STATE_IDLE,
  STATE_READY,
  STATE_FIGHTING,
  STATE_REACTING,
  STATE_COOLDOWN
};

enum DifficultyLevel : uint8_t {
  DIFFICULTY_NONE = 0,
  DIFFICULTY_EASY = 1,
  DIFFICULTY_NORMAL = 2,
  DIFFICULTY_ADVANCED = 3,
  DIFFICULTY_PRO = 4
};

enum MoveType : uint8_t {
  MOVE_NONE = 0,
  MOVE_PUNCH = 1,
  MOVE_FEINT = 2
};

enum PunchId : uint8_t {
  PUNCH_NONE = 0,
  PUNCH_JAB = 1,
  PUNCH_CROSS = 2,
  PUNCH_LEFT_HOOK = 3,
  PUNCH_RIGHT_HOOK = 4,
  PUNCH_LEFT_UPPER = 5,
  PUNCH_RIGHT_UPPER = 6
};

enum GuardCommand : uint8_t {
  GUARD_NONE = 0,
  GUARD_LEFT_HEAD = 1,
  GUARD_RIGHT_HEAD = 2,
  GUARD_LEFT_BODY = 3,
  GUARD_RIGHT_BODY = 4,
  GUARD_PING = 99
};

struct Move {
  PunchId id;
  MoveType type;
};

constexpr Move Jab() {
  return { PUNCH_JAB, MOVE_PUNCH };
}

constexpr Move Cross() {
  return { PUNCH_CROSS, MOVE_PUNCH };
}

constexpr Move LeftHook() {
  return { PUNCH_LEFT_HOOK, MOVE_PUNCH };
}

constexpr Move RightHook() {
  return { PUNCH_RIGHT_HOOK, MOVE_PUNCH };
}

constexpr Move LeftUpper() {
  return { PUNCH_LEFT_UPPER, MOVE_PUNCH };
}

constexpr Move RightUpper() {
  return { PUNCH_RIGHT_UPPER, MOVE_PUNCH };
}

constexpr Move JabFeint() {
  return { PUNCH_JAB, MOVE_FEINT };
}

constexpr Move CrossFeint() {
  return { PUNCH_CROSS, MOVE_FEINT };
}

constexpr Move END() {
  return { PUNCH_NONE, MOVE_NONE };
}

#endif
