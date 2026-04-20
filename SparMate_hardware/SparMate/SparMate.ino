#include "config.h"
#include "comms.h"
#include "state_machine.h"

void setup() {
  Serial.begin(DEBUG_BAUD_RATE);
  Serial2.begin(UART_BAUD_RATE, SERIAL_8N1, UART2_RX_PIN, UART2_TX_PIN);

  comms_init();
  state_init();
}

void loop() {
  if (button_normal_pressed()) {
  Serial.println("EASY");
}
  uint32_t now = millis();
  comms_update(now);
  state_update(now);
}
