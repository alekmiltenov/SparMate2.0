#include "config.h"
#include "comms.h"
#include "state_machine.h"

void setup() {
  Serial.begin(115200);
  delay(500);
  Serial.println("=== SparMate Debug Start ===");

  comms_init();
  state_init();
}

void loop() {
  uint32_t now = millis();
  comms_update(now);
  state_update(now);
}
