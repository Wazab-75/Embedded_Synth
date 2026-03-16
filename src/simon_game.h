#ifndef SIMON_GAME_H
#define SIMON_GAME_H

#include <U8g2lib.h>
#include <stdint.h>
#include <bitset>

#define SIMON_MAX_LEN 20
#define SIMON_NOTE_COUNT 4

// Indices of the 4 rightmost white keys: F4, G4, A4, B4
extern const uint8_t simonKeyMap[SIMON_NOTE_COUNT];

enum SimonState {
  SIMON_IDLE,
  SIMON_SHOWING,
  SIMON_WAITING,
  SIMON_SUCCESS,
  SIMON_FAIL
};

struct SimonGame {
  uint8_t sequence[SIMON_MAX_LEN];
  uint8_t length;
  uint8_t showIndex;
  uint8_t inputIndex;
  SimonState state;
  uint32_t lastStepTime;
  uint16_t showIntervalMs;
  bool showingNote;       // true = note visible, false = gap between notes
  uint32_t score;
};

void simonInit(SimonGame &game);
void simonStartNewRound(SimonGame &game);
void simonUpdate(SimonGame &game, uint32_t now);
bool simonHandleKeyPress(SimonGame &game, std::bitset<12> unifiedMatrix, uint32_t now);
void simonDrawDisplay(U8G2_SSD1305_128X32_ADAFRUIT_F_HW_I2C &u8g2, SimonGame &game);

#endif
