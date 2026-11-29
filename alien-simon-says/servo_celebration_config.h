#ifndef SERVO_GAME_OVER_CONFIG_H
#define SERVO_GAME_OVER_CONFIG_H

#if defined(WOKWI_SIM)
#define SERVO_GAME_OVER_EXTEND_ANGLE 0U
#define SERVO_GAME_OVER_RETRACT_ANGLE 180U
#define SERVO_GAME_OVER_HOLD_MS 3000UL
#define SERVO_GAME_OVER_RETRACT_ALLOWANCE_MS 3000UL
#else
#ifndef SERVO_GAME_OVER_EXTEND_ANGLE
#define SERVO_GAME_OVER_EXTEND_ANGLE 0U
#endif
#ifndef SERVO_GAME_OVER_RETRACT_ANGLE
#define SERVO_GAME_OVER_RETRACT_ANGLE 90U // resting angle, also used at power-up
#endif
#ifndef SERVO_GAME_OVER_HOLD_MS
#define SERVO_GAME_OVER_HOLD_MS 1000UL
#endif
#ifndef SERVO_GAME_OVER_RETRACT_ALLOWANCE_MS
#define SERVO_GAME_OVER_RETRACT_ALLOWANCE_MS 2500UL
#endif
#endif

#ifndef SERVO_TRAVEL_MS
#define SERVO_TRAVEL_MS 2500UL // full open or close at constant speed
#endif
#ifndef SERVO_REVERSED
#define SERVO_REVERSED 1
#endif

#include <stdbool.h>
#include <stdint.h>

#define SERVO_DEFAULT_MIN_PULSE_US 700U
#define SERVO_DEFAULT_MAX_PULSE_US 2300U
#define SERVO_PWM_CPU_HZ 16000000UL
#define SERVO_PWM_PRESCALER 8UL
#define SERVO_TIMER_TICKS_PER_US 2U
#define SERVO_PWM_FRAME_TICKS 40000UL
#define SERVO_PWM_FRAME_US (SERVO_PWM_FRAME_TICKS * SERVO_PWM_PRESCALER / (SERVO_PWM_CPU_HZ / 1000000UL))
#define SERVO_PWM_TOP_TICKS (SERVO_PWM_FRAME_TICKS - 1UL)

static inline uint16_t servoAngleToPulseTicks(uint8_t angle) {
  if (angle > 180U) angle = 180U;
  const uint32_t pulseUs = SERVO_DEFAULT_MIN_PULSE_US +
    ((uint32_t)(SERVO_DEFAULT_MAX_PULSE_US - SERVO_DEFAULT_MIN_PULSE_US) * angle) / 180UL;
  return (uint16_t)(pulseUs * SERVO_TIMER_TICKS_PER_US);
}

// Pulse for a game angle, with the configured direction applied.
static inline uint16_t servoGameTicks(uint8_t angle) {
  if (angle > 180U) angle = 180U;
#if SERVO_REVERSED
  angle = (uint8_t)(180U - angle);
#endif
  return servoAngleToPulseTicks(angle);
}

// Constant-speed move: the pulse elapsedMs after leaving `from` towards `to`.
// fullSpan ticks take SERVO_TRAVEL_MS, so a shorter move takes less time.
static inline uint16_t servoSlewTicks(uint16_t from, uint16_t to, uint32_t elapsedMs,
                                      uint16_t fullSpan) {
  if (elapsedMs >= SERVO_TRAVEL_MS) return to;
  const uint32_t moved = elapsedMs * fullSpan / SERVO_TRAVEL_MS;
  if (to >= from) {
    return moved >= (uint32_t)(to - from) ? to : (uint16_t)(from + moved);
  }
  return moved >= (uint32_t)(from - to) ? to : (uint16_t)(from - moved);
}

typedef void (*ServoPulseWriter)(uint16_t ticks);

static inline uint8_t servoWriteGameOverTargetIfLost(bool playerLost, uint8_t angle,
                                                      ServoPulseWriter writePulse) {
  if (!playerLost || writePulse == 0) return 0;
  writePulse(servoGameTicks(angle));
  return 1;
}

#endif
