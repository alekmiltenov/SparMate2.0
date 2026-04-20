#ifndef STATE_MACHINE_H
#define STATE_MACHINE_H

#include "types.h"

void state_init();
void state_update(uint32_t now);

RobotState state_get_state();
uint8_t state_get_difficulty();

#endif
