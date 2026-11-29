#include <Arduino.h>
#include <EEPROM.h>
#include <Wire.h>
#include <SoftwareSerial.h>
#include <Adafruit_NeoPixel.h>
#include <DFRobotDFPlayerMini.h>
#include <simon.h>
#if !defined(WOKWI_SIM)
#include <Entropy.h>
#include <avr/wdt.h>
#endif
#include "game_settings.h"
#include "audio_completion_filter.h"
#include "button_mapping.h"
#include "audio_track_config.h"
#include "first_color_journal.h"
#include "game_count_store.h"
#include "score_stats_store.h"
#include "game_sequence.h"
#include "player_led_feedback.h"
#include "servo_celebration_config.h"
#include "motor_loss_reaction.h"
#include "motor_drive_config.h"

#if MOTOR_MAX_RUN_MS < SERVO_TRAVEL_MS + MOTOR_LOSS_FAILSAFE_MS + SERVO_GAME_OVER_RETRACT_ALLOWANCE_MS
#error "MOTOR_MAX_RUN_MS must cover the whole loss sequence"
#endif

#if !defined(F_CPU) || F_CPU != SERVO_PWM_CPU_HZ
#error "Timer1 servo PWM requires a 16 MHz Uno-class AVR"
#endif

// Uno R3 pin map (see README.md).
static const uint8_t BUTTON_PINS[5] = {6, 7, 8, A0, A1}; // four play controls left-to-right, then Start
static const char CUE_COLOR_LETTERS[BUTTON_MAPPING_COUNT] = {'R', 'G', 'B', 'Y'};
static const uint8_t SERVO_PIN = 9;
static const uint8_t START_LED_PIN = A3; // lit Start button LED: A3 -> LED +; LED - -> GND (user-verified rating, no external resistor)
static const uint16_t START_LED_BLINK_MS = 500;
static const uint8_t MOTOR_M1A_PIN = 5;
static const uint8_t MOTOR_M1B_PIN = A2;
static const uint8_t MP3_RX_PIN = 10; // Uno RX <- DFPlayer TX
static const uint8_t MP3_TX_PIN = 11; // Uno TX -> 1 kOhm -> DFPlayer RX
static const uint16_t DEBOUNCE_MS = 25;
static const uint16_t CUE_GAP_MS = SETTING_CUE_GAP_MS;
static const uint16_t BUTTON_FEEDBACK_DARK_MS = SETTING_BUTTON_FEEDBACK_DARK_MS;
static const uint16_t SEQUENCE_CUE_MS = SETTING_SEQUENCE_CUE_MS;
static const uint32_t CUE_TIMEOUT_MS = 2500UL;
static const uint32_t START_COUNTDOWN_TIMEOUT_MS = 18000UL; // 0005-start-countdown.mp3 is 16.5 s
static const uint16_t ENTROPY_ACQUIRE_TIMEOUT_MS = 1200U;
static const uint32_t GAME_OVER_MIN_MS = SETTING_GAME_OVER_MIN_MS;
static const uint32_t SCORE_PAGE_MS = SETTING_SCORE_PAGE_MS;
static const uint32_t BUTTON_MAPPING_DEMO_DURATION_MS = 2750UL;
static const uint16_t IDLE_BREATH_STEP_MS = 20U; // LED refresh interval for the idle breathing fade
static const uint16_t IDLE_BREATH_PERIOD_MS = 3000U; // dark -> full -> dark
static const uint32_t MAX_COMPLETED_ROUNDS = UINT32_MAX;
static const uint32_t EEPROM_MAGIC = 0x53494D4FUL;
static const uint32_t EEPROM_CHECK_XOR = 0xA55A39C6UL;

struct ButtonDebouncer {
  uint8_t pin;
  bool rawPressed;
  bool pressed;
  uint32_t changedAt;
};

struct BestScoreRecord {
  uint32_t magic;
  uint32_t score;
  uint32_t check;
};

static const uint16_t GAME_COUNT_EEPROM_ADDRESS = sizeof(BestScoreRecord);
static_assert(GAME_COUNT_EEPROM_ADDRESS + GAME_COUNT_STORE_BYTES == SCORE_STATS_STORE_BASE,
              "Session count must immediately follow the best-score record");
static_assert(SCORE_STATS_STORE_BASE + SCORE_STATS_STORE_BYTES <= FIRST_COLOR_JOURNAL_BASE,
              "Score statistics must fit before the first-color journal");
static_assert(PLAYER_LED_SYMBOL_COUNT * PLAYER_LED_PIXELS_PER_SYMBOL == PLAYER_LED_PIXEL_COUNT,
              "Each Simon symbol must map to its configured number of NeoPixels");
static_assert(PLAYER_LED_SYMBOL_COUNT == FIRST_COLOR_COUNT,
              "First-color journal and play-button symbols must match");
static_assert(BUTTON_MAPPING_COUNT == PLAYER_LED_SYMBOL_COUNT,
              "Each play-button position must map to one cue color");

ButtonDebouncer buttons[5];
uint32_t bestScore = 0;
uint32_t completedRounds = 0;
uint32_t totalGamesPlayed = 0;
uint32_t scoreSampleCount = 0;
uint64_t scoreSum = 0;
bool gameSessionActive = false;
uint32_t roundLength = 1;
uint32_t sequenceSeed = 1;
uint32_t buttonMappingState = 1;
uint8_t buttonToCueColor[BUTTON_MAPPING_COUNT] = {0U, 1U, 2U, 3U};
GameSequenceStream sequenceTailState;
GameSequenceStream playbackState;
GameSequenceStream answerState;
SIMON simonGame;
uint8_t answerChunkSymbols[SIMON_MAXSIZE];
uint8_t answerChunkLength = 0;
uint8_t answerChunkIndex = 0;
uint8_t firstGameSymbol = 0;
uint8_t previousFirstColor = FIRST_COLOR_NONE;
bool firstColorRecordedForGame = false;
uint32_t playbackIndex = 0;
uint32_t answerIndex = 0;
uint32_t stateStartedAt = 0;
uint32_t idlePageStartedAt = 0;
uint32_t buttonMappingDemoStartedAt = 0;
uint32_t idleDanceStepAt = 0;
uint32_t buttonFeedbackStartedAt = 0;
uint32_t gameOverStartedAt = 0;
uint32_t audioStartedAt = 0;
uint32_t servoExtendedAt = 0;
uint32_t lcdWaitStartedAt = 0;
uint8_t cueSymbol = 0;
uint8_t pendingAnswer = 0xFF;
uint8_t idlePage = 0;
bool buttonMappingDemoPending = false;
bool buttonMappingDemoActive = false;
uint32_t buttonMappingDemoRound = 0UL;
bool startConsumed = false;
bool serialStartPending = false;
char serialCommandBuffer[6] = {0};
uint8_t serialCommandLength = 0U;
bool serialCommandOverflow = false;
bool restartAfterGameOver = false;
bool audioRunning = false;
bool audioNeedsInitialStop = true; // DFPlayer may outlive an MCU reset
bool audioFinished = false;
bool audioIsGameOver = false;
uint8_t activeAudioTrack = 0;
bool servoIsExtended = false;
bool servoRetractionPending = false;
bool lcdInitialized = false;
uint8_t lcdInitStage = 0;
bool celebrationWaitingForAudio = false;
bool lossAudioError = false;
bool gameOverWasPlayerLoss = false;
bool lossRestartReady = false;
bool lossServoReturnReported = false;
MotorLossReaction motorLossReaction;
bool motorActive = false;
uint32_t motorStartedAt = 0U;

SoftwareSerial mp3Serial(MP3_RX_PIN, MP3_TX_PIN);
Adafruit_NeoPixel playerStrips[PLAYER_LED_SYMBOL_COUNT] = {
  Adafruit_NeoPixel(PLAYER_LED_PIXELS_PER_SYMBOL, PLAYER_LED_DATA_PINS[0], NEO_GRB + NEO_KHZ800),
  Adafruit_NeoPixel(PLAYER_LED_PIXELS_PER_SYMBOL, PLAYER_LED_DATA_PINS[1], NEO_GRB + NEO_KHZ800),
  Adafruit_NeoPixel(PLAYER_LED_PIXELS_PER_SYMBOL, PLAYER_LED_DATA_PINS[2], NEO_GRB + NEO_KHZ800),
  Adafruit_NeoPixel(PLAYER_LED_PIXELS_PER_SYMBOL, PLAYER_LED_DATA_PINS[3], NEO_GRB + NEO_KHZ800)
};
DFRobotDFPlayerMini mp3;
bool mp3Ready = false;

enum GameState : uint8_t {
  IDLE,
  SHOW_INITIAL_MAPPING,
  PLAY_CUE,
  CUE_SOUND,
  CUE_GAP,
  WAIT_RELEASE_BEFORE_INPUT,
  WAIT_INPUT,
  BUTTON_FEEDBACK,
  WAIT_INPUT_RELEASE,
  CELEBRATION,
  GAME_OVER
};

GameState gameState = IDLE;

static bool elapsed(uint32_t now, uint32_t start, uint32_t duration) {
  return (uint32_t)(now - start) >= duration;
}

static uint32_t xorshift32(uint32_t &value) {
  return gameSequenceXorshift32(&value);
}

static bool makeSeed(uint32_t *seedOut) {
  if (seedOut == 0) return false;
#if defined(WOKWI_SIM)
  // Wokwi seeds are host-injected (random per normal build, explicit for tests);
  // the serial seed log preserves replay, and simulation never claims hardware RNG.
#ifndef WOKWI_INITIAL_SEED
#define WOKWI_INITIAL_SEED 1UL
#endif
  static uint32_t nextSimulationSeed = (uint32_t)WOKWI_INITIAL_SEED;
  if (nextSimulationSeed == 0U) nextSimulationSeed = 0x6D2B79F5UL;
  *seedOut = nextSimulationSeed;
  xorshift32(nextSimulationSeed);
  return true;
#else
  // Collect one jitter-derived seed before gameplay, then stop WDT interrupts.
  Entropy.initialize();
  const uint32_t entropyStartedAt = millis();
  while (Entropy.available() == 0U) {
    if (elapsed(millis(), entropyStartedAt, ENTROPY_ACQUIRE_TIMEOUT_MS)) {
      wdt_disable();
      return false;
    }
    delay(1);
  }
  *seedOut = Entropy.random();
  wdt_disable();
  if (*seedOut == 0U) *seedOut = 0x6D2B79F5UL;
  return true;
#endif
}

static uint8_t nextSymbol(GameSequenceStream &stream) {
  return gameSequenceNextSymbol(&stream);
}

static uint8_t nextAudioSymbol(uint32_t &stream) {
  return (uint8_t)(xorshift32(stream) >> 30);
}

static void sendLcdCommand(uint8_t command) {
  Wire.beginTransmission(0x3E);
  Wire.write((uint8_t)0x80); // Seeed Grove library: command control byte
  Wire.write(command);
  Wire.endTransmission();
}

static bool serviceLcdInitialization(uint32_t now) {
  static const uint16_t waitsMs[] = {50, 5, 1, 1, 1, 2, 2};
  if (lcdInitialized) return true;
  if (!elapsed(now, lcdWaitStartedAt, waitsMs[lcdInitStage])) return false;

  switch (lcdInitStage) {
    case 0: case 1: case 2: case 3:
      sendLcdCommand(0x28); // 4-bit, two-line, 5x8 font, per Seeed library
      break;
    case 4:
      sendLcdCommand(0x0C); // display on, cursor/blink off
      break;
    case 5:
      sendLcdCommand(0x01); // clear display
      break;
    case 6:
      sendLcdCommand(0x06); // left-to-right entry mode
      lcdInitialized = true;
      return true;
  }
  ++lcdInitStage;
  lcdWaitStartedAt = now;
  return false;
}

static void updateDisplay(const char *line1, const char *line2) {
  char first[17];
  char second[17];
  memset(first, ' ', 16);
  memset(second, ' ', 16);
  first[16] = '\0';
  second[16] = '\0';
  for (uint8_t i = 0; i < 16 && line1[i]; ++i) first[i] = line1[i];
  for (uint8_t i = 0; i < 16 && line2[i]; ++i) second[i] = line2[i];

  sendLcdCommand(0x80); // DDRAM row 0, column 0
  Wire.beginTransmission(0x3E);
  Wire.write((uint8_t)0x40); // Seeed Grove library: display-data control byte
  Wire.write((const uint8_t *)first, 16);
  Wire.endTransmission();

  sendLcdCommand(0xC0); // DDRAM row 1, column 0
  Wire.beginTransmission(0x3E);
  Wire.write((uint8_t)0x40);
  Wire.write((const uint8_t *)second, 16);
  Wire.endTransmission();
}

static void showIdlePage(uint32_t now) {
  char value[17];
  if (idlePage == 0U) {
    snprintf(value, sizeof(value), "YOUR:%010lu", (unsigned long)completedRounds);
  } else {
    snprintf(value, sizeof(value), "BEST:%010lu", (unsigned long)bestScore);
  }
  updateDisplay("PRESS START", value);
  idlePageStartedAt = now;
}

static void refreshActiveScoreDisplay() {
  char line1[17];
  char line2[17];
  snprintf(line1, sizeof(line1), "SCORE:%010lu", (unsigned long)completedRounds);
  snprintf(line2, sizeof(line2), "BEST:%010lu", (unsigned long)bestScore);
  updateDisplay(line1, line2);
}

static void allLedsOff();
static bool showButtonMapping();
static void writePlayerPixel(uint8_t pixel, uint8_t red, uint8_t green, uint8_t blue);
static void showPlayerStrips();
static void logButtonMapping(uint32_t effectiveRound);

static void beginButtonMappingDemo(uint32_t effectiveRound) {
  // Each six-pixel strip is aligned with one left-to-right button position.
  // Recolor all four groups in one show() so the complete map is
  // visible simultaneously without relying on the buttons' casing colors.
  if (!showButtonMapping()) {
    buttonMappingDemoActive = false;
    return;
  }
  buttonMappingDemoRound = effectiveRound;
  buttonMappingDemoStartedAt = millis();
  buttonMappingDemoActive = true;
#if defined(WOKWI_SIM)
  Serial.print(F("SIM_BUTTON_DEMO_START:"));
  Serial.print(buttonMappingDemoRound);
  Serial.print(':');
  Serial.println(buttonMappingDemoStartedAt);
  Serial.print(F("SIM_BUTTON_DEMO_MAP:"));
  Serial.print(buttonMappingDemoRound);
  Serial.print(':');
  for (uint8_t position = 0U; position < BUTTON_MAPPING_COUNT; ++position) {
    Serial.print(buttonToCueColor[position]);
  }
  Serial.println();
#endif
}

static void serviceIdleDance(uint32_t now) {
  if (!elapsed(now, idleDanceStepAt, IDLE_BREATH_STEP_MS)) return;
  idleDanceStepAt = now;
  // Triangle wave 0..255 over the breath period, squared for a smoother fade.
  const uint16_t half = IDLE_BREATH_PERIOD_MS / 2U;
  const uint16_t phase = (uint16_t)(now % IDLE_BREATH_PERIOD_MS);
  const uint16_t ramp = phase < half ? phase : (uint16_t)(IDLE_BREATH_PERIOD_MS - phase);
  const uint16_t tri = (uint16_t)(((uint32_t)ramp * 255UL) / half);
  const uint16_t level = (uint16_t)((tri * tri) / 255U);
  for (uint8_t pixel = 0U; pixel < PLAYER_LED_PIXEL_COUNT; ++pixel) {
    const PlayerLedRgb &c = PLAYER_LED_COLORS[playerLedStripForPixel(pixel)];
    writePlayerPixel(pixel, (uint8_t)((c.red * level) / 255U),
                     (uint8_t)((c.green * level) / 255U),
                     (uint8_t)((c.blue * level) / 255U));
  }
  showPlayerStrips();
}

static void serviceButtonMappingDemo(uint32_t now) {
  if (!buttonMappingDemoActive ||
      !elapsed(now, buttonMappingDemoStartedAt, BUTTON_MAPPING_DEMO_DURATION_MS)) return;
  allLedsOff();
  buttonMappingDemoActive = false;
#if defined(WOKWI_SIM)
  Serial.print(F("SIM_BUTTON_DEMO_END:"));
  Serial.print(buttonMappingDemoRound);
  Serial.print(':');
  Serial.println(millis());
#endif
}

static void logButtonMapping(uint32_t effectiveRound) {
#if defined(WOKWI_SIM)
  Serial.print(F("SIM_BUTTON_MAP:"));
  Serial.print(effectiveRound);
  Serial.print(':');
  for (uint8_t position = 0U; position < BUTTON_MAPPING_COUNT; ++position) {
    Serial.print(buttonToCueColor[position]);
  }
  Serial.println();
#else
  (void)effectiveRound;
#endif
}

static void logInputMapping(uint32_t effectiveRound) {
#if defined(WOKWI_SIM)
  Serial.print(F("SIM_INPUT_MAP_ON:"));
  Serial.print(effectiveRound);
  Serial.print(':');
  for (uint8_t position = 0U; position < BUTTON_MAPPING_COUNT; ++position) {
    Serial.print(buttonToCueColor[position]);
  }
  Serial.print(':');
  Serial.println(millis());
#else
  (void)effectiveRound;
#endif
}

static void writePlayerPixel(uint8_t pixel, uint8_t red, uint8_t green, uint8_t blue) {
  const uint8_t strip = playerLedStripForPixel(pixel);
  if (strip >= PLAYER_LED_SYMBOL_COUNT) return;
  const uint8_t stripPixel = playerLedPixelWithinStrip(pixel);
  playerStrips[strip].setPixelColor(
      stripPixel, playerStrips[strip].Color(red, green, blue));
}

static void showPlayerStrips() {
  for (uint8_t strip = 0U; strip < PLAYER_LED_SYMBOL_COUNT; ++strip) {
    playerStrips[strip].show();
  }
}

static void writeServoPulseTicks(uint16_t ticks) {
  OCR1A = ticks;
}

static void setMotorForward(void) {
  // Forward is M1A PWM with M1B LOW. Duty stays 0 until serviceMotorDrive() ramps it.
  digitalWrite(MOTOR_M1B_PIN, LOW);
  motorStartedAt = millis();
  motorActive = true;
#if defined(WOKWI_SIM)
  Serial.print(F("SIM_MOTOR_ON:"));
  Serial.println(motorStartedAt);
#endif
}

static void stopMotor(void) {
  uint8_t m1a = 1U;
  uint8_t m1b = 1U;
  mdd3aStopInputs(&m1a, &m1b);
  motorActive = false;
  // digitalWrite also detaches D5 from Timer0 PWM, so this always ends at LOW/LOW.
  digitalWrite(MOTOR_M1A_PIN, m1a ? HIGH : LOW);
  digitalWrite(MOTOR_M1B_PIN, m1b ? HIGH : LOW);
#if defined(WOKWI_SIM)
  Serial.print(F("SIM_MOTOR_OFF:"));
  Serial.println(millis());
#endif
}

static void serviceMotorDrive(uint32_t now) {
  if (!motorActive) return;
  uint32_t since = now - motorStartedAt;
  if (motorRunExpired(since)) {
    stopMotor(); // hard run cap, independent of audio completion
    return;
  }
  uint8_t duty = motorDriveDuty(since);
  if (duty == 0U) digitalWrite(MOTOR_M1A_PIN, LOW);
  else analogWrite(MOTOR_M1A_PIN, duty);
}

static void initializeMotorOutputs(void) {
  uint8_t m1a = 1U;
  uint8_t m1b = 1U;
  mdd3aStopInputs(&m1a, &m1b);
  // Set safe stop inputs before changing the pins from high-impedance inputs.
  digitalWrite(MOTOR_M1A_PIN, m1a ? HIGH : LOW);
  digitalWrite(MOTOR_M1B_PIN, m1b ? HIGH : LOW);
  pinMode(MOTOR_M1A_PIN, OUTPUT);
  pinMode(MOTOR_M1B_PIN, OUTPUT);
}

// The servo moves at constant speed (SERVO_TRAVEL_MS for a full open or close).
static uint16_t servoFromTicks = 0U;
static uint16_t servoToTicks = 0U;
static uint16_t servoCurrentTicks = 0U;
static uint32_t servoMoveStartedAt = 0U;

static void setServoTarget(uint8_t angle) {
  servoFromTicks = servoCurrentTicks;
  servoToTicks = servoGameTicks(angle);
  servoMoveStartedAt = millis();
}

static void serviceServo(uint32_t now) {
  if (servoCurrentTicks == servoToTicks) return;
  const uint16_t openTicks = servoGameTicks(SERVO_GAME_OVER_EXTEND_ANGLE);
  const uint16_t closedTicks = servoGameTicks(SERVO_GAME_OVER_RETRACT_ANGLE);
  const uint16_t fullSpan = openTicks > closedTicks ? openTicks - closedTicks
                                                    : closedTicks - openTicks;
  servoCurrentTicks = servoSlewTicks(servoFromTicks, servoToTicks,
                                     now - servoMoveStartedAt, fullSpan);
  writeServoPulseTicks(servoCurrentTicks);
}

static void initializeServoPwm(uint8_t initialAngle) {
  // Uno Timer1 runs Fast PWM mode 14: 16 MHz / 8 / (39999 + 1) = 50 Hz.
  // D9/OC1A updates in hardware, so SoftwareSerial interrupt blocking cannot stretch pulses.
  pinMode(SERVO_PIN, OUTPUT);
  TCCR1A = 0;
  TCCR1B = 0;
  TCNT1 = 0;
  ICR1 = (uint16_t)SERVO_PWM_TOP_TICKS;
  servoCurrentTicks = servoToTicks = servoFromTicks = servoGameTicks(initialAngle);
  writeServoPulseTicks(servoCurrentTicks); // startup goes straight to this position
  TCCR1A = _BV(COM1A1) | _BV(WGM11); // non-inverting OC1A, WGM13:0 = 14
  TCCR1B = _BV(WGM13) | _BV(WGM12) | _BV(CS11); // prescaler 8
}

static void setLed(uint8_t symbol, bool on) {
  const uint8_t position = buttonMappingPositionForColor(buttonToCueColor, symbol);
  if (position >= BUTTON_MAPPING_COUNT) {
    allLedsOff();
    return;
  }
  if (!playerLedSetMappedCue(buttonToCueColor, symbol, on, writePlayerPixel)) return;
  showPlayerStrips();
#if defined(WOKWI_SIM)
  if (on) {
    Serial.print(F("SIM_MAPPED_LED_ON:"));
    Serial.print(symbol);
    Serial.print(':');
    Serial.print(position);
    Serial.print(':');
    Serial.println(millis());
  }
#endif
}

static bool showButtonMapping() {
  if (!playerLedSetButtonMapping(buttonToCueColor, writePlayerPixel)) {
    allLedsOff();
    return false;
  }
  showPlayerStrips();
  return true;
}

static void allLedsOff() {
  for (uint8_t strip = 0U; strip < PLAYER_LED_SYMBOL_COUNT; ++strip) {
    playerStrips[strip].clear();
  }
  showPlayerStrips();
}

static void saveBestScore() {
  BestScoreRecord record;
  record.magic = EEPROM_MAGIC;
  record.score = bestScore;
  record.check = EEPROM_MAGIC ^ bestScore ^ EEPROM_CHECK_XOR;
  EEPROM.put(0, record);
}

static void readBestScore() {
  BestScoreRecord record;
  EEPROM.get(0, record);
  if (record.magic == EEPROM_MAGIC &&
      record.check == (EEPROM_MAGIC ^ record.score ^ EEPROM_CHECK_XOR) &&
      record.score <= MAX_COMPLETED_ROUNDS) {
    bestScore = record.score;
  } else {
    bestScore = 0;
  }
}

static uint8_t readEepromByte(uint16_t address, void *context) {
  (void)context;
  return EEPROM.read((int)address);
}

static void updateEepromByte(uint16_t address, uint8_t value, void *context) {
  (void)context;
  EEPROM.update((int)address, value);
}

static void loadTotalGamesPlayed() {
  totalGamesPlayed = gameCountStoreLoad(readEepromByte, NULL,
                                        GAME_COUNT_EEPROM_ADDRESS);
}

static void recordSuccessfulGameStart() {
  totalGamesPlayed = gameCountStoreIncrement(readEepromByte, updateEepromByte,
                                              NULL, GAME_COUNT_EEPROM_ADDRESS);
}

static void loadScoreStats() {
  ScoreStatsRecord stats;
  if (scoreStatsStoreRead(readEepromByte, NULL, SCORE_STATS_STORE_BASE, &stats)) {
    scoreSampleCount = stats.sampleCount;
    scoreSum = stats.scoreSum;
  } else {
    scoreSampleCount = 0U;
    scoreSum = 0U;
  }
}

static void recordCurrentSessionScore() {
  if (!gameSessionActive) return;

  scoreStatsStoreAdd(readEepromByte, updateEepromByte, NULL,
                     SCORE_STATS_STORE_BASE, completedRounds);
  gameSessionActive = false;
  loadScoreStats();
}

static void loadPreviousFirstColor() {
#if defined(WOKWI_SIM)
#ifndef WOKWI_PREVIOUS_FIRST_COLOR
#define WOKWI_PREVIOUS_FIRST_COLOR FIRST_COLOR_NONE
#endif
  previousFirstColor = (WOKWI_PREVIOUS_FIRST_COLOR < PLAYER_LED_SYMBOL_COUNT)
      ? (uint8_t)WOKWI_PREVIOUS_FIRST_COLOR
      : FIRST_COLOR_NONE;
#else
  FirstColorJournalEntry entry;
  previousFirstColor = firstColorJournalRead(readEepromByte, NULL, &entry)
      ? entry.color
      : FIRST_COLOR_NONE;
#endif
}

static void rememberFirstColor(uint8_t color) {
  previousFirstColor = color;
#if !defined(WOKWI_SIM)
  firstColorJournalAppend(readEepromByte, updateEepromByte, NULL, color);
#endif
  firstColorRecordedForGame = true;
}

static void prepareGameSequence(uint32_t seed) {
  // Keep the sequence streaming and unbounded; SIMON's fixed-size object is
  // used below only as a rolling answer verifier.
  firstGameSymbol = gameSequenceChooseFirst(&sequenceTailState, seed);
}

static bool prepareAnswerChunk() {
  const uint32_t remaining = roundLength - answerIndex;
  answerChunkLength = remaining < SIMON_MAXSIZE
      ? (uint8_t)remaining
      : (uint8_t)SIMON_MAXSIZE;
  answerChunkIndex = 0U;
  if (answerChunkLength == 0U) return false;

  for (uint8_t i = 0U; i < answerChunkLength; ++i) {
    const uint32_t symbolIndex = answerIndex + i;
    answerChunkSymbols[i] = symbolIndex == 0U
        ? firstGameSymbol
        : nextSymbol(answerState);
  }
  simonGame.clear();
  return simonGame.setSequence(answerChunkSymbols, answerChunkLength);
}

static void drainAudioEvents(bool allowActiveCueCompletion) {
  if (!mp3Ready) return;
  while (mp3.available()) {
    uint8_t type = mp3.readType();
    uint16_t parameter = mp3.read();
    if (type == DFPlayerError) {
      if (gameState == GAME_OVER &&
          motorLossReaction.phase == MOTOR_LOSS_PLAYING && audioRunning) {
        lossAudioError = true;
      }
#if defined(WOKWI_SIM)
      Serial.print(F("SIM_DFPLAYER_ERROR:"));
      Serial.println(parameter);
#endif
      continue;
    }
    if (type != DFPlayerPlayFinished || parameter == 0) continue;

    const bool activeLossTrack = gameState == GAME_OVER &&
      motorLossReaction.phase == MOTOR_LOSS_PLAYING &&
      activeAudioTrack == AUDIO_GAME_OVER_LOSS_TRACK;
    const bool isGameOverEvent = gameState == GAME_OVER && !activeLossTrack;
    bool accepted = allowActiveCueCompletion &&
      audioCompletionMatches(parameter, activeAudioTrack, audioRunning,
                             isGameOverEvent || (audioIsGameOver && !activeLossTrack));
    if (accepted) audioFinished = true;
#if defined(WOKWI_SIM)
    if (accepted) {
      Serial.print(F("SIM_AUDIO_DONE:"));
      Serial.println(parameter);
    } else if (gameState == GAME_OVER) {
      Serial.print(F("SIM_GAMEOVER_EVENT_DRAINED:"));
      Serial.println(parameter);
    }
#endif
  }
}

static void stopAudio() {
  drainAudioEvents(false);
  if (mp3Ready && (audioRunning || audioNeedsInitialStop)) {
    mp3.stop();
    audioNeedsInitialStop = false;
  }
  audioRunning = false;
  audioFinished = false;
  audioIsGameOver = false;
  lossAudioError = false;
  activeAudioTrack = 0;
  drainAudioEvents(false);
}

static void stopSequenceCueAudio(uint8_t symbol) {
  drainAudioEvents(false);
#if defined(WOKWI_SIM)
  Serial.print(F("SIM_CUE_STOP_REQUEST:"));
  Serial.print(symbol);
  Serial.print(':');
  Serial.println(millis());
#endif
  // Stop is deliberately idempotent at the fixed cue deadline. A delayed
  // same-track completion event cannot make an active cue evade its 2 s bound.
  if (mp3Ready) mp3.stop();
  audioNeedsInitialStop = false;
  audioRunning = false;
  audioFinished = false;
  audioIsGameOver = false;
  activeAudioTrack = 0;
  drainAudioEvents(false);
}

static void startTrack(uint8_t track, bool gameOverTrack = false) {
  stopAudio(); // stop and drain prior status before the next track can become active
  drainAudioEvents(false);
  activeAudioTrack = track;
  audioIsGameOver = gameOverTrack;
  audioFinished = false;
  lossAudioError = false;
  audioRunning = mp3Ready;
  audioStartedAt = millis();
  if (mp3Ready) mp3.playMp3Folder(track); // /mp3/0001-button1.mp3 through /mp3/0006-play-again.mp3 (matched by leading digits)
#if defined(WOKWI_SIM)
  if (mp3Ready) {
    Serial.print(F("SIM_AUDIO_START:"));
    Serial.println(track);
  } else {
    Serial.print(F("SIM_AUDIO_INIT_NOT_READY:"));
    Serial.println(track);
  }
#endif
}

static bool serviceCueAudio(uint32_t now) {
  if (!audioRunning) return true;
  drainAudioEvents(true);
  if (audioFinished) {
    audioRunning = false;
    audioFinished = false;
    audioIsGameOver = false;
    activeAudioTrack = 0;
    return true;
  }
  const uint32_t timeoutMs = activeAudioTrack == AUDIO_START_COUNTDOWN_TRACK
      ? START_COUNTDOWN_TIMEOUT_MS : CUE_TIMEOUT_MS;
  if (elapsed(now, audioStartedAt, timeoutMs)) {
    stopAudio(); // bounded recovery when the module/card does not report completion
    return true;
  }
  return false;
}

static void applyMotorLossActions(const MotorLossActions &actions) {
  if (actions.stopMotor) stopMotor();
  if (actions.retractServo) {
    setServoTarget(SERVO_GAME_OVER_RETRACT_ANGLE);
    servoExtendedAt = millis();
    servoIsExtended = false;
    servoRetractionPending = true;
    lossServoReturnReported = false;
#if defined(WOKWI_SIM)
    Serial.print(F("SIM_SERVO_RETRACT:"));
    Serial.println(servoExtendedAt);
#endif
  }
  if (actions.extendServo) {
    setServoTarget(SERVO_GAME_OVER_EXTEND_ANGLE);
    servoExtendedAt = millis();
    servoIsExtended = true;
    servoRetractionPending = false;
#if defined(WOKWI_SIM)
    Serial.print(F("SIM_SERVO_EXTEND:"));
    Serial.println(servoExtendedAt);
#endif
  }
  if (actions.stopAudio) stopAudio();
  if (actions.startAudio) startTrack(AUDIO_GAME_OVER_LOSS_TRACK, true);
  if (actions.driveMotor) setMotorForward();
  if (actions.startGame) lossRestartReady = true;
}

static void serviceMotorLossReaction(uint32_t now) {
  // Process the hard deadline before any queued finish event. A finish first
  // observed at/after 7 s is not allowed to extend the absolute bound.
  MotorLossActions service = motorLossService(&motorLossReaction, now,
      SERVO_TRAVEL_MS, SERVO_GAME_OVER_RETRACT_ALLOWANCE_MS);
  if (service.stopAudio) {
#if defined(WOKWI_SIM)
    Serial.print(F("SIM_LOSS_WATCHDOG:"));
    Serial.println(now);
#endif
    audioFinished = false;
  }
  // Also starts the sound and motor once the servo has opened.
  applyMotorLossActions(service);

  if (motorLossReaction.phase == MOTOR_LOSS_PLAYING && lossAudioError) {
#if defined(WOKWI_SIM)
    Serial.print(F("SIM_LOSS_AUDIO_FAILED:"));
    Serial.println(now);
#endif
    lossAudioError = false;
    applyMotorLossActions(motorLossFail(&motorLossReaction, now));
  } else if (motorLossReaction.phase == MOTOR_LOSS_PLAYING && audioFinished) {
    const uint16_t completedTrack = activeAudioTrack;
    audioFinished = false;
    audioRunning = false;
    audioIsGameOver = false;
    activeAudioTrack = 0U;
    bool accepted = false;
    MotorLossActions actions = motorLossComplete(&motorLossReaction, completedTrack,
        AUDIO_GAME_OVER_LOSS_TRACK, now, &accepted);
    if (accepted) {
#if defined(WOKWI_SIM)
      Serial.print(F("SIM_LOSS_AUDIO_COMPLETE:"));
      Serial.println(now);
#endif
      applyMotorLossActions(actions);
    }
  }

  service = motorLossService(&motorLossReaction, now,
      SERVO_TRAVEL_MS, SERVO_GAME_OVER_RETRACT_ALLOWANCE_MS);
  applyMotorLossActions(service);
  if (motorLossReaction.phase == MOTOR_LOSS_READY) {
    servoRetractionPending = false;
    if (!lossServoReturnReported) {
      lossServoReturnReported = true;
#if defined(WOKWI_SIM)
      Serial.print(F("SIM_SERVO_RETRACT_DONE:"));
      Serial.println(now);
#endif
    }
  }
}

static void beginGameOver(uint32_t now, bool playerLost) {
  recordCurrentSessionScore();
  allLedsOff();
  char line[17];
  snprintf(line, sizeof(line), "SCORE %lu", (unsigned long)completedRounds);
  updateDisplay("GAME OVER", line);
  gameOverStartedAt = millis();
  uint32_t randomTrackState = sequenceSeed ^ now ^ micros();
  if (randomTrackState == 0) randomTrackState = 0x6D2B79F5UL;
  uint8_t randomTrack = (uint8_t)(nextAudioSymbol(randomTrackState) % AUDIO_LAST_CUE_TRACK + 1U);
  uint8_t track = gameOverAudioTrack(playerLost, randomTrack);
  gameState = GAME_OVER;
  gameOverWasPlayerLoss = playerLost;
  lossRestartReady = false;
  lossServoReturnReported = false;
  // A loss plays AUDIO_GAME_OVER_LOSS_TRACK only after the servo has opened.
  if (playerLost && mp3Ready) stopAudio();
  else startTrack(track, true);
  Serial.println(F("GAME_OVER"));
#if defined(WOKWI_SIM)
  Serial.print(F("SIM_GAME_OVER_START:"));
  Serial.println(gameOverStartedAt);
#endif
  MotorLossActions actions = motorLossBegin(&motorLossReaction, millis(),
                                              playerLost, mp3Ready);
  if (playerLost && !mp3Ready) {
#if defined(WOKWI_SIM)
    Serial.print(F("SIM_LOSS_AUDIO_INIT_FAILED:"));
    Serial.println(millis());
#endif
  }
  applyMotorLossActions(actions);
}

static void beginRound(uint32_t now) {
  roundLength = completedRounds + 1UL;
  allLedsOff();
  buttonFeedbackStartedAt = 0UL;
  playbackState = sequenceTailState;
  answerState = sequenceTailState;
  playbackIndex = 0;
  answerIndex = 0;
  pendingAnswer = 0xFF;
  if (!prepareAnswerChunk()) {
    beginGameOver(now, false);
    return;
  }
  refreshActiveScoreDisplay();
  gameState = PLAY_CUE;
  stateStartedAt = now;
  Serial.println(F("ROUND_START"));
}

#if defined(WOKWI_SIM)
static void logSimulationScoreState() {
  Serial.print(F("SIM_SCORE_STATE:"));
  Serial.print(completedRounds);
  Serial.print(':');
  Serial.println(bestScore);
}
#endif

static void beginGame() {
  startConsumed = true;
  uint32_t freshSeed = 0U;
  if (!makeSeed(&freshSeed)) {
    allLedsOff();
    updateDisplay("RANDOM NOT READY", "RELEASE & RETRY");
    idlePageStartedAt = millis();
    Serial.println(F("ENTROPY_TIMEOUT"));
    return;
  }
  recordSuccessfulGameStart();
  gameSessionActive = true;
  completedRounds = 0;
#if defined(WOKWI_SIM) && defined(WOKWI_TEST_CHUNK_BOUNDARY)
  completedRounds = 10UL;
  Serial.println(F("SIM_TEST_CHUNK_BOUNDARY"));
#endif
  sequenceSeed = freshSeed;
  prepareGameSequence(sequenceSeed);
  buttonMappingReset(buttonToCueColor);
  buttonMappingState = buttonMappingSeed(sequenceSeed);
  buttonMappingDemoPending = false;
  buttonMappingDemoActive = false;
  buttonMappingDemoRound = 0UL;
  firstColorRecordedForGame = false;
  allLedsOff();
  refreshActiveScoreDisplay();
  Serial.println(F("GAME_START"));
#if defined(WOKWI_SIM)
  Serial.println(F("SIM_GAME_START"));
  Serial.print(F("SIM_GAMES_PLAYED:"));
  Serial.println(totalGamesPlayed);
  Serial.print(F("SIM_GAME_SEED:"));
  Serial.println(sequenceSeed);
  logSimulationScoreState();
#endif
  logButtonMapping(1UL);
  startTrack(AUDIO_START_COUNTDOWN_TRACK); // round 1 waits for it to finish
  beginButtonMappingDemo(1UL);
  gameState = SHOW_INITIAL_MAPPING;
}

static void restartActiveGame() {
  recordCurrentSessionScore();
  stopAudio();
  allLedsOff();
  gameState = IDLE;
  completedRounds = 0;
  roundLength = 1;
  celebrationWaitingForAudio = false;
  firstColorRecordedForGame = false;
  restartAfterGameOver = false;
  Serial.println(F("GAME_RESET"));
#if defined(WOKWI_SIM)
  Serial.println(F("SIM_GAME_RESET"));
#endif
  beginGame();
}

static void enterIdle(uint32_t now) {
  stopAudio();
  allLedsOff();
  idlePage = 0;
  gameState = IDLE;
  showIdlePage(now);
}

static void completeCorrectAnswer(uint32_t now) {
  allLedsOff();
  ++completedRounds; // called only after a full round is correctly entered
  if (completedRounds > bestScore) {
    bestScore = completedRounds;
    saveBestScore();
  }
  refreshActiveScoreDisplay();
#if defined(WOKWI_SIM)
  logSimulationScoreState();
#endif
  Serial.println(F("ROUND_COMPLETE"));
#if defined(WOKWI_SIM)
  Serial.println(F("SIM_ROUND_COMPLETE"));
#endif
#if defined(WOKWI_SIM) && defined(WOKWI_TEST_CHUNK_BOUNDARY)
  if (completedRounds == 11UL) {
    gameState = IDLE; // End the test build after the chunk-boundary answer is accepted.
    return;
  }
#endif

  // Stop safely before the completed-round counter would wrap and corrupt
  // roundLength; this is only a technical overflow safeguard.
  if (completedRounds >= MAX_COMPLETED_ROUNDS) {
    beginGameOver(now, false); // technical exhaustion is not a player loss
    return;
  }
#if defined(WOKWI_SIM) && defined(WOKWI_TEST_BUTTON_REMAP)
  if (completedRounds == 4UL) {
    Serial.println(F("SIM_TEST_BUTTON_REMAP_DONE"));
    gameState = IDLE;
    return;
  }
#endif

  if (completedRounds % 3UL == 0) {
    if (!buttonMappingShuffle(buttonToCueColor, &buttonMappingState)) {
      beginGameOver(now, false);
      return;
    }
    logButtonMapping(completedRounds + 1UL);
    buttonMappingDemoRound = completedRounds + 1UL;
    buttonMappingDemoPending = true;
    startTrack(AUDIO_ROUND_CELEBRATION_TRACK);
    celebrationWaitingForAudio = true;
    gameState = CELEBRATION;
    return;
  }

  beginRound(now);
}

static void updateButtons(uint32_t now) {
  for (uint8_t i = 0; i < 5; ++i) {
    bool sampledPressed = digitalRead(buttons[i].pin) == LOW;
    if (sampledPressed != buttons[i].rawPressed) {
      buttons[i].rawPressed = sampledPressed;
      buttons[i].changedAt = now;
    }
    if (buttons[i].pressed != buttons[i].rawPressed &&
        elapsed(now, buttons[i].changedAt, DEBOUNCE_MS)) {
      buttons[i].pressed = buttons[i].rawPressed;
    }
  }
}

static bool serialCommandEquals(const char *expected) {
  uint8_t index = 0U;
  while (expected[index] != '\0') {
    if (index >= serialCommandLength || serialCommandBuffer[index] != expected[index]) {
      return false;
    }
    ++index;
  }
  return index == serialCommandLength;
}

static void printAverageScore() {
  uint32_t whole = 0U;
  uint8_t hundredths = 0U;
  if (!scoreStatsAverageHundredths(scoreSampleCount, scoreSum,
                                   &whole, &hundredths)) {
    Serial.print(F("N/A"));
    return;
  }

  Serial.print((unsigned long)whole);
  Serial.print('.');
  if (hundredths < 10U) Serial.print('0');
  Serial.print((unsigned int)hundredths);
}

// USB Serial only: the games count and average are never shown on the player LCD.
static void printGameStats() {
  Serial.println(F("STATS_HEADER,best_rounds,average_rounds,games_played"));
  Serial.print(F("STATS,"));
  Serial.print((unsigned long)bestScore);
  Serial.print(',');
  printAverageScore();
  Serial.print(',');
  Serial.println((unsigned long)totalGamesPlayed);
}

static void processSerialCommand() {
  if (serialCommandOverflow) {
    Serial.println(F("SERIAL_COMMAND_TOO_LONG"));
  } else if (serialCommandEquals("STATS")) {
    printGameStats();
  } else if (serialCommandEquals("START") || serialCommandEquals("S")) {
    serialStartPending = true;
    Serial.println(F("SERIAL_START_REQUESTED"));
  } else if (serialCommandLength > 0U) {
    Serial.println(F("SERIAL_UNKNOWN_COMMAND"));
  }
  serialCommandLength = 0U;
  serialCommandBuffer[0] = '\0';
  serialCommandOverflow = false;
}

static void pollSerialStartCommand() {
  while (Serial.available() > 0) {
    const int received = Serial.read();
    if (received == '\r' || received == '\n') {
      processSerialCommand();
    } else if (received >= ' ' && received <= '~') {
      if (serialCommandLength < sizeof(serialCommandBuffer) - 1U) {
        char commandChar = (char)received;
        if (commandChar >= 'a' && commandChar <= 'z') commandChar -= ('a' - 'A');
        serialCommandBuffer[serialCommandLength++] = commandChar;
        serialCommandBuffer[serialCommandLength] = '\0';
      } else {
        serialCommandOverflow = true;
      }
    }
  }
}

static uint8_t countPlayButtonsDown(uint8_t *onlyButton) {
  uint8_t count = 0;
  for (uint8_t i = 0; i < 4; ++i) {
    if (buttons[i].pressed) {
      ++count;
      *onlyButton = i;
    }
  }
  return count;
}

static bool playButtonsReleased() {
  for (uint8_t i = 0; i < 4; ++i) {
    if (buttons[i].pressed) return false;
  }
  return true;
}

static void failAnswer(uint32_t now, const __FlashStringHelper *reason) {
  Serial.println(reason);
  beginGameOver(now, true);
}

void setup() {
  Serial.begin(115200); // diagnostics stay on Uno D0/D1
  initializeMotorOutputs();
  stopMotor();
  Wire.begin();
  Wire.setWireTimeout(25000UL, true); // Bound LCD I2C transactions if the bus stalls.
  lcdWaitStartedAt = millis();
  for (uint8_t strip = 0U; strip < PLAYER_LED_SYMBOL_COUNT; ++strip) {
    playerStrips[strip].begin();
    playerStrips[strip].setBrightness(PLAYER_LED_BRIGHTNESS);
  }
  playerLedSetAllMappedColors(writePlayerPixel);
  showPlayerStrips();
  delay(500);
  allLedsOff();
  const uint32_t now = millis();
  for (uint8_t i = 0; i < 5; ++i) {
    buttons[i].pin = BUTTON_PINS[i];
    pinMode(buttons[i].pin, INPUT_PULLUP);
    buttons[i].rawPressed = digitalRead(buttons[i].pin) == LOW;
    buttons[i].pressed = buttons[i].rawPressed;
    buttons[i].changedAt = now;
  }
  pinMode(START_LED_PIN, OUTPUT);
  digitalWrite(START_LED_PIN, LOW);
  readBestScore();
  loadTotalGamesPlayed();
  loadScoreStats();
  loadPreviousFirstColor();
  initializeServoPwm(SERVO_GAME_OVER_RETRACT_ANGLE);
  mp3Serial.begin(9600);
  // No reset/ACK wait: initialization is bounded; missing player/card is handled as silence.
  mp3Ready = mp3.begin(mp3Serial, false, false);
  if (mp3Ready) mp3.volume(SETTING_AUDIO_VOLUME);
#if defined(WOKWI_SIM)
  Serial.println(F("SIM_MODE: DFPlayer protocol mock; visual speaker has no playback"));
#endif
  gameState = IDLE;

}

void loop() {
  const uint32_t now = millis();
  serviceServo(millis());
  pollSerialStartCommand();
  updateButtons(now);
  // Start button light: dark when idle; lit START_LED_BLINK_MS (500 ms) after each Start press.
  static bool startLedPrev = false;
  static uint32_t startLedUntil = 0;
  if (buttons[4].pressed && !startLedPrev && (int32_t)(now - startLedUntil) >= 0) startLedUntil = now + START_LED_BLINK_MS;
  startLedPrev = buttons[4].pressed;
  digitalWrite(START_LED_PIN, ((int32_t)(now - startLedUntil) < 0) ? HIGH : LOW);
  if (!serviceLcdInitialization(now)) return;
  if (idlePageStartedAt == 0) {
    startConsumed = buttons[4].pressed;
    showIdlePage(now);
    Serial.println(F("READY"));
  }
  bool startActionHandled = false;
  const bool serialStartAction = serialStartPending;
  serialStartPending = false;
  if (!buttons[4].pressed) {
    startConsumed = false;
  } else if (!startConsumed) {
    startActionHandled = true;
    startConsumed = true;
  }
  if (!startActionHandled && serialStartAction) {
    startActionHandled = true;
  }
  if (startActionHandled) {
    if (gameState == IDLE) {
      beginGame();
    } else if (gameState == GAME_OVER) {
      if (gameOverWasPlayerLoss) {
        MotorLossActions actions = motorLossQueueRestart(&motorLossReaction, millis());
        applyMotorLossActions(actions);
      } else {
        restartAfterGameOver = true;
      }
      Serial.println(F("GAME_RESET_QUEUED"));
#if defined(WOKWI_SIM)
      Serial.println(F("SIM_GAME_RESET_QUEUED"));
#endif
    } else {
      restartActiveGame();
    }
  }

  switch (gameState) {
    case IDLE:
      if (!startActionHandled) serviceIdleDance(now);
      if (!startActionHandled && elapsed(now, idlePageStartedAt, SCORE_PAGE_MS)) {
        idlePage = (uint8_t)((idlePage + 1U) % 2U);
        showIdlePage(now);
      }
      break;

    case SHOW_INITIAL_MAPPING:
      serviceButtonMappingDemo(millis());
      if (!buttonMappingDemoActive && serviceCueAudio(now)) beginRound(millis());
      break;

    case PLAY_CUE:
      if (playbackIndex >= roundLength) {
        if (!showButtonMapping()) {
          beginGameOver(millis(), false);
          break;
        }
        logInputMapping(roundLength);
        gameState = WAIT_RELEASE_BEFORE_INPUT;
        break;
      }
      cueSymbol = playbackIndex == 0U ? firstGameSymbol : nextSymbol(playbackState);
      if (!firstColorRecordedForGame) {
        rememberFirstColor(firstGameSymbol);
#if defined(WOKWI_SIM)
        Serial.print(F("SIM_FIRST_COLOR:"));
        Serial.println(firstGameSymbol);
#endif
      }
      setLed(cueSymbol, true);
      stateStartedAt = millis(); // the two-second deadline begins when the pixel is lit
#if defined(WOKWI_SIM)
      Serial.print(F("SIM_CUE_ON:"));
      Serial.print(cueSymbol);
      Serial.print(':');
      Serial.println(stateStartedAt);
#endif
      startTrack((uint8_t)(cueSymbol + 1U));
      gameState = CUE_SOUND;
      break;

    case CUE_SOUND:
      serviceCueAudio(now); // natural completion must not shorten the light cue
      if (elapsed(now, stateStartedAt, SEQUENCE_CUE_MS)) {
        setLed(cueSymbol, false);
        const uint32_t cueOffAt = millis();
#if defined(WOKWI_SIM)
        Serial.print(F("SIM_CUE_OFF:"));
        Serial.print(cueSymbol);
        Serial.print(':');
        Serial.println(cueOffAt);
#endif
        stopSequenceCueAudio(cueSymbol);
        ++playbackIndex;
        stateStartedAt = cueOffAt; // preserve the full 180 ms dark gap from pixel-off
        gameState = CUE_GAP;
      }
      break;

    case CUE_GAP:
      if (elapsed(now, stateStartedAt, CUE_GAP_MS)) {
#if defined(WOKWI_SIM)
        Serial.print(F("SIM_CUE_GAP_DONE:"));
        Serial.print(cueSymbol);
        Serial.print(':');
        Serial.println(now);
#endif
        gameState = PLAY_CUE;
      }
      break;

    case WAIT_RELEASE_BEFORE_INPUT: {
      uint8_t heldButton = 0xFF;
      if (countPlayButtonsDown(&heldButton) >= 2) {
        failAnswer(now, F("WRONG_CHORD"));
      } else if (playButtonsReleased()) {
        gameState = WAIT_INPUT;
#if defined(WOKWI_SIM)
        Serial.print(F("SIM_INPUT_READY:"));
        Serial.println(now);
#endif
      }
      break;
    }

    case WAIT_INPUT: {
      uint8_t pressedButton = 0xFF;
      uint8_t pressedCount = countPlayButtonsDown(&pressedButton);
      if (pressedCount >= 2) {
        failAnswer(now, F("WRONG_CHORD"));
      } else if (pressedCount == 1) {
        pendingAnswer = buttonMappingColorForPosition(buttonToCueColor, pressedButton);
        if (pendingAnswer >= BUTTON_MAPPING_COUNT) {
          failAnswer(now, F("WRONG_ANSWER"));
          break;
        }
        const uint32_t inputPressedAt = millis();
        if (!playerLedSetButtonMappingWithColorOff(
                buttonToCueColor, pendingAnswer, writePlayerPixel)) {
          allLedsOff();
          beginGameOver(inputPressedAt, false);
          break;
        }
        showPlayerStrips();
        buttonFeedbackStartedAt = millis();
#if defined(WOKWI_SIM)
        const uint32_t mappedLedOffAt = buttonFeedbackStartedAt;
        Serial.print(F("SIM_MAPPED_LED_OFF:"));
        Serial.print(pendingAnswer);
        Serial.print(':');
        Serial.print(pressedButton);
        Serial.print(':');
        Serial.println(mappedLedOffAt);
        Serial.print(F("SIM_BUTTON_INPUT:"));
        Serial.print(pressedButton);
        Serial.print(':');
        Serial.print(pendingAnswer);
        Serial.print(':');
        Serial.println(inputPressedAt);
        Serial.print(F("SIM_INPUT_PRESS:"));
        Serial.print(pendingAnswer);
        Serial.print(':');
        Serial.println(inputPressedAt);
#endif
        gameState = BUTTON_FEEDBACK;
      }
      break;
    }

    case BUTTON_FEEDBACK: {
      uint8_t heldButton = 0xFF;
      const uint32_t feedbackNow = millis();
      if (countPlayButtonsDown(&heldButton) >= 2) {
        failAnswer(feedbackNow, F("WRONG_CHORD"));
      } else if (elapsed(feedbackNow, buttonFeedbackStartedAt,
                         BUTTON_FEEDBACK_DARK_MS)) {
        if (!showButtonMapping()) {
          beginGameOver(millis(), false);
          break;
        }
        const uint8_t mappedPosition =
            buttonMappingPositionForColor(buttonToCueColor, pendingAnswer);
        const uint32_t restoredAt = millis();
#if defined(WOKWI_SIM)
        Serial.print(F("SIM_MAPPED_LED_RESTORE:"));
        Serial.print(pendingAnswer);
        Serial.print(':');
        Serial.print(mappedPosition);
        Serial.print(':');
        Serial.println(restoredAt);
#endif
        gameState = WAIT_INPUT_RELEASE;
      }
      break;
    }

    case WAIT_INPUT_RELEASE: {
      uint8_t pressedButton = 0xFF;
      uint8_t pressedCount = countPlayButtonsDown(&pressedButton);
      if (pressedCount >= 2) {
        failAnswer(now, F("WRONG_CHORD"));
      } else if (playButtonsReleased()) {
#if defined(WOKWI_SIM)
        Serial.print(F("SIM_INPUT_RELEASE:"));
        Serial.print(pendingAnswer);
        Serial.print(':');
        Serial.println(now);
#endif
        simonGame.add(pendingAnswer);
        ++answerIndex;
        ++answerChunkIndex;
        pendingAnswer = 0xFF;
        if (!simonGame.setSequence(answerChunkSymbols, answerChunkIndex) ||
            !simonGame.verify()) {
          failAnswer(now, F("WRONG_ANSWER"));
        } else if (answerIndex == roundLength) {
          completeCorrectAnswer(now);
        } else if (answerChunkIndex == answerChunkLength) {
          if (!prepareAnswerChunk()) {
            beginGameOver(now, false);
          } else {
            gameState = WAIT_INPUT;
          }
        } else {
          gameState = WAIT_INPUT;
        }
      }
      break;
    }

    case CELEBRATION:
      if (celebrationWaitingForAudio && serviceCueAudio(now)) {
        celebrationWaitingForAudio = false;
      }
      if (!celebrationWaitingForAudio && buttonMappingDemoPending) {
        buttonMappingDemoPending = false;
        beginButtonMappingDemo(buttonMappingDemoRound);
      }
      serviceButtonMappingDemo(millis());
      if (!celebrationWaitingForAudio && !buttonMappingDemoPending &&
          !buttonMappingDemoActive) beginRound(millis());
      break;

    case GAME_OVER: {
      if (gameOverWasPlayerLoss) {
        if (motorLossReaction.phase == MOTOR_LOSS_PLAYING) drainAudioEvents(true);
        else drainAudioEvents(false);
        serviceMotorLossReaction(millis());
        serviceMotorDrive(millis());
      } else {
        drainAudioEvents(false); // ignore the unrelated technical Game Over track
        if (elapsed(now, gameOverStartedAt, GAME_OVER_MIN_MS)) stopAudio();
      }

      const bool lossReturnReady = !gameOverWasPlayerLoss ||
          motorLossReaction.phase == MOTOR_LOSS_READY;
      const bool queuedLossRestart = gameOverWasPlayerLoss && lossRestartReady;
      const bool screenMinimumElapsed = elapsed(now, gameOverStartedAt, GAME_OVER_MIN_MS);
      if (lossReturnReady && (queuedLossRestart || screenMinimumElapsed) &&
          !servoIsExtended && !servoRetractionPending) {
        stopAudio();
#if defined(WOKWI_SIM)
        Serial.print(F("SIM_GAME_OVER_STOP:"));
        Serial.println(now);
#endif
        const bool restartQueued = gameOverWasPlayerLoss
            ? lossRestartReady
            : restartAfterGameOver;
        restartAfterGameOver = false;
        lossRestartReady = false;
        gameOverWasPlayerLoss = false;
        motorLossReset(&motorLossReaction);
        enterIdle(now);
        if (restartQueued) {
          Serial.println(F("GAME_RESET"));
#if defined(WOKWI_SIM)
          Serial.println(F("SIM_GAME_RESET"));
#endif
          beginGame();
        }
      }
      break;
    }
  }
}
