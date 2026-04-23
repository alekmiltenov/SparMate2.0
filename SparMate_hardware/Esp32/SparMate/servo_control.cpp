#include "servo_control.h"

#include "config.h"

static Servo servoJab;
static Servo servoCross;
static Servo servoLeftHook;
static Servo servoRightHook;
static Servo servoLeftUpper;
static Servo servoRightUpper;

static ActivePunch activePunch = {nullptr, 0, PUNCH_IDLE, 0, false };

static void configure_servo(Servo& servo, uint8_t pin) {
  servo.setPeriodHertz(50);
  servo.attach(pin);
}

void servo_control_init() {
  configure_servo(servoJab, SERVO_JAB_PIN);
  configure_servo(servoCross, SERVO_CROSS_PIN);
  configure_servo(servoLeftHook, SERVO_LEFT_HOOK_PIN);
  configure_servo(servoRightHook, SERVO_RIGHT_HOOK_PIN);
  configure_servo(servoLeftUpper, SERVO_LEFT_UPPER_PIN);
  configure_servo(servoRightUpper, SERVO_RIGHT_UPPER_PIN);

  servo_home_all();
}

void servo_home_all() {
  // Staggered writes prevent simultaneous inrush current from six high-torque
  // servos which can brown-out the ESP32. delay() is intentional here — this
  // function is only called during stop/reset, never inside the real-time loop.
  servoJab.write(SERVO_JAB_HOME_ANGLE);        delay(15);
  servoCross.write(SERVO_CROSS_HOME_ANGLE);    delay(15);
  servoLeftHook.write(SERVO_LEFT_HOOK_HOME_ANGLE);  delay(15);
  servoRightHook.write(SERVO_RIGHT_HOOK_HOME_ANGLE); delay(15);
  servoLeftUpper.write(SERVO_LEFT_UPPER_HOME_ANGLE); delay(15);
  servoRightUpper.write(SERVO_RIGHT_UPPER_HOME_ANGLE); delay(15);

  activePunch.servo = nullptr;
  activePunch.homeAngle = 0;
  activePunch.phase = PUNCH_IDLE;
  activePunch.phaseStart = 0;
  activePunch.isFeint = false;
}

void punch_start(Servo* s, uint8_t homeAngle, bool feint, uint32_t now) {
  if (s == nullptr) {
    activePunch.phase = PUNCH_IDLE;
    return;
  }

  activePunch.servo = s;
  activePunch.homeAngle = homeAngle;
  activePunch.phase = PUNCH_STRIKING;
  activePunch.phaseStart = now;
  activePunch.isFeint = feint;

  s->write(feint ? FEINT_EXTENDED_ANGLE : PUNCH_EXTENDED_ANGLE);
}

bool punch_update(uint32_t now) {
  if (activePunch.phase != PUNCH_IDLE) {
    if (now - activePunch.phaseStart > 1000) {
      activePunch.phase = PUNCH_IDLE;
      activePunch.servo = nullptr;
      return true;
    }
  }

  if (activePunch.phase == PUNCH_IDLE) {
    return true;
  }

  uint16_t holdDuration = activePunch.isFeint ? FEINT_HOLD_MS : PUNCH_HOLD_MS;
  uint32_t elapsed = now - activePunch.phaseStart;

  switch (activePunch.phase) {
    case PUNCH_STRIKING:
      if (elapsed >= SERVO_STRIKE_TRAVEL_MS) {
        activePunch.phase = PUNCH_HOLDING;
        activePunch.phaseStart = now;
      }
      break;

    case PUNCH_HOLDING:
      if (elapsed >= holdDuration) {
        if (activePunch.servo != nullptr) {
          activePunch.servo->write(activePunch.homeAngle);
        }
        activePunch.phase = PUNCH_RETURNING;
        activePunch.phaseStart = now;
      }
      break;

    case PUNCH_RETURNING:
      if (elapsed >= SERVO_RETURN_TRAVEL_MS) {
        activePunch.servo = nullptr;
        activePunch.phase = PUNCH_IDLE;
        return true;
      }
      break;

    case PUNCH_IDLE:
    default:
      activePunch.phase = PUNCH_IDLE;
      return true;
  }

  return false;
}

bool punch_is_idle() {
  return activePunch.phase == PUNCH_IDLE;
}

void execute_move(const Move& mv, uint32_t now) {
  if (mv.type == MOVE_NONE) {
    return;
  }

  Serial.print("[MOVE] id=");
  Serial.println(mv.id);

  Servo* servo = nullptr;
  uint8_t homeAngle = 0;

  switch (mv.id) {
    case PUNCH_JAB:
      servo = &servoJab;
      homeAngle = SERVO_JAB_HOME_ANGLE;
      break;

    case PUNCH_CROSS:
      servo = &servoCross;
      homeAngle = SERVO_CROSS_HOME_ANGLE;
      break;

    case PUNCH_LEFT_HOOK:
      servo = &servoLeftHook;
      homeAngle = SERVO_LEFT_HOOK_HOME_ANGLE;
      break;

    case PUNCH_RIGHT_HOOK:
      servo = &servoRightHook;
      homeAngle = SERVO_RIGHT_HOOK_HOME_ANGLE;
      break;

    case PUNCH_LEFT_UPPER:
      servo = &servoLeftUpper;
      homeAngle = SERVO_LEFT_UPPER_HOME_ANGLE;
      break;

    case PUNCH_RIGHT_UPPER:
      servo = &servoRightUpper;
      homeAngle = SERVO_RIGHT_UPPER_HOME_ANGLE;
      break;

    case PUNCH_NONE:
    default:
      return;
  }

  punch_start(servo, homeAngle, mv.type == MOVE_FEINT, now);
}
