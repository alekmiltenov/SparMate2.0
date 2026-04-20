#ifndef COMMS_H
#define COMMS_H

#include "types.h"

struct Button {
  uint8_t pin;
  bool lastState;
  bool currentState;
  uint32_t lastChangeTime;
  bool pressedEvent;
};

void comms_init();
void comms_update(uint32_t now);

GuardCommand comms_dequeue_command();
bool comms_take_emergency_stop();
uint8_t comms_take_difficulty_override();

bool button_start_pressed();
bool button_easy_pressed();
bool button_normal_pressed();
bool button_advanced_pressed();
bool button_pro_pressed();

#endif
