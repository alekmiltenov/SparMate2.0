#ifndef SERVO_CONTROL_H
#define SERVO_CONTROL_H

#include <ESP32Servo.h>

#include "types.h"

enum PunchPhase : uint8_t {
  PUNCH_IDLE = 0,
  PUNCH_STRIKING,
  PUNCH_HOLDING,
  PUNCH_RETURNING
};

struct ActivePunch {
  Servo* servo;
  uint8_t homeAngle;
  PunchPhase phase;
  uint32_t phaseStart;
  bool isFeint;
};

void servo_control_init();
void servo_home_all();

void punch_start(Servo* s, uint8_t homeAngle, bool feint, uint32_t now);
bool punch_update(uint32_t now);
bool punch_is_idle();

void execute_move(const Move& mv, uint32_t now);

#endif
