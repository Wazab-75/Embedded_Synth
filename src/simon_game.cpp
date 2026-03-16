#include "simon_game.h"
#include <Arduino.h>

const uint8_t simonKeyMap[SIMON_NOTE_COUNT] = {5, 7, 9, 11}; // F4, G4, A4, B4
static const char* simonNoteLabels[SIMON_NOTE_COUNT] = {"F", "G", "A", "B"};

#define BOX_W 28
#define BOX_H 22
#define BOX_Y 2
#define BOX_GAP 4
#define BOX_START_X 4

static uint32_t rng = 12345;

static uint8_t simonRandom4() {
  rng ^= rng << 13;
  rng ^= rng >> 17;
  rng ^= rng << 5;
  return rng % SIMON_NOTE_COUNT;
}

void simonInit(SimonGame &g) {
  g = {.length = 0, .showIndex = 0, .inputIndex = 0,
       .state = SIMON_IDLE, .lastStepTime = 0,
       .showIntervalMs = 400, .showingNote = false, .score = 0};
  rng = micros();
}

void simonStartNewRound(SimonGame &g) {
  if (g.length < SIMON_MAX_LEN)
    g.sequence[g.length++] = simonRandom4();
  g.showIndex = 0;
  g.inputIndex = 0;
  g.state = SIMON_SHOWING;
  g.lastStepTime = millis();
  g.showingNote = true;
}

void simonUpdate(SimonGame &g, uint32_t now) {
  uint32_t elapsed = now - g.lastStepTime;

  if (g.state == SIMON_SHOWING) {
    uint32_t threshold = g.showingNote ? g.showIntervalMs : g.showIntervalMs / 2;
    if (elapsed >= threshold) {
      if (g.showingNote) {
        g.showingNote = false;
      } else {
        g.showIndex++;
        if (g.showIndex >= g.length) {
          g.state = SIMON_WAITING;
          g.inputIndex = 0;
        } else {
          g.showingNote = true;
        }
      }
      g.lastStepTime = now;
    }
  } else if ((g.state == SIMON_SUCCESS || g.state == SIMON_FAIL) && elapsed >= 1000) {
    if (g.state == SIMON_SUCCESS) {
      simonStartNewRound(g);
    } else {
      g.score = g.length > 1 ? g.length - 1 : 0;
      g.length = 0;
      g.state = SIMON_IDLE;
    }
  }
}

bool simonHandleKeyPress(SimonGame &g, std::bitset<12> unifiedMatrix, uint32_t now) {
  static std::bitset<12> prevMatrix(0xFFF);  // all high = nothing pressed at init

  bool anyHandled = false;

  for (int i = 0; i < SIMON_NOTE_COUNT; i++) {
    uint8_t bit = simonKeyMap[i];
    bool currPressed = !unifiedMatrix[bit];  // active-low: 0 = pressed
    bool prevPressed = !prevMatrix[bit];

    if (currPressed && !prevPressed) {       // rising edge (new press)
      if (g.state == SIMON_IDLE) {
        simonStartNewRound(g);
        anyHandled = true;
      } else if (g.state == SIMON_WAITING) {
        if (i == g.sequence[g.inputIndex]) {
          if (++g.inputIndex >= g.length) {
            g.state = SIMON_SUCCESS;
            g.score = g.length;
            g.lastStepTime = now;
          }
          anyHandled = true;
        } else {
          g.state = SIMON_FAIL;
          g.lastStepTime = now;
        }
      }
    }
  }

  prevMatrix = unifiedMatrix;
  return anyHandled;
}

static void drawNoteBox(U8G2_SSD1305_128X32_ADAFRUIT_F_HW_I2C &u8g2,
                         uint8_t idx, bool filled) {
  int x = BOX_START_X + idx * (BOX_W + BOX_GAP);
  const char* label = simonNoteLabels[idx];
  if (filled) u8g2.drawBox(x, BOX_Y, BOX_W, BOX_H);
  else u8g2.drawFrame(x, BOX_Y, BOX_W, BOX_H);
  if (filled) u8g2.setDrawColor(0);
  int tw = u8g2.getStrWidth(label);
  u8g2.drawStr(x + (BOX_W - tw) / 2, BOX_Y + BOX_H - 6, label);
  u8g2.setDrawColor(1);
}

static void drawAllBoxes(U8G2_SSD1305_128X32_ADAFRUIT_F_HW_I2C &u8g2,
                          int fillIdx, bool fillAll = false) {
  for (int i = 0; i < SIMON_NOTE_COUNT; i++)
    drawNoteBox(u8g2, i, fillAll || i == fillIdx);
}

void simonDrawDisplay(U8G2_SSD1305_128X32_ADAFRUIT_F_HW_I2C &u8g2, SimonGame &g) {
  u8g2.clearBuffer();
  u8g2.setFont(u8g2_font_ncenB08_tr);

  switch (g.state) {
    case SIMON_IDLE:
      drawAllBoxes(u8g2, -1);
      u8g2.drawStr(2, 32, "Press key to start!");
      break;
    case SIMON_SHOWING: {
      int fill = g.showingNote ? g.sequence[g.showIndex] : -1;
      drawAllBoxes(u8g2, fill);
      u8g2.setCursor(0, 32);
      u8g2.print("Len:");
      u8g2.print(g.length);
      break;
    }
    case SIMON_WAITING:
      drawAllBoxes(u8g2, -1);
      u8g2.setCursor(0, 32);
      u8g2.print("Your turn! ");
      u8g2.print(g.inputIndex + 1);
      u8g2.print("/");
      u8g2.print(g.length);
      break;
    case SIMON_SUCCESS:
      drawAllBoxes(u8g2, -1, true);
      u8g2.drawStr(2, 32, "Correct! Next...");
      break;
    case SIMON_FAIL:
      u8g2.drawStr(2, 12, "Game Over!");
      u8g2.setCursor(2, 28);
      u8g2.print("Score: ");
      u8g2.print(g.length > 1 ? g.length - 1 : 0);
      break;
  }
}
