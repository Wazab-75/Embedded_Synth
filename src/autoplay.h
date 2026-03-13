#ifndef AUTOPLAY_H
#define AUTOPLAY_H

#include <U8g2lib.h>
#include <stdint.h>

#define MELODY_COUNT 3
#define MELODY_MAX_LEN 32

struct MelodyNote {
  uint8_t note;
  uint16_t durationMs;
};

struct Melody {
  const char* name;
  const MelodyNote* notes;
  uint8_t length;
};

struct AutoplayState {
  uint8_t currentMelody;
  uint8_t noteIndex;
  uint32_t lastNoteTime;
  bool playing;
};

extern const Melody melodies[MELODY_COUNT];

void autoplayInit(AutoplayState &s);
void autoplayToggle(AutoplayState &s);
void autoplayNext(AutoplayState &s);
void autoplayUpdate(AutoplayState &s, volatile uint32_t* stepSizeArray, uint32_t now);
void autoplayDrawDisplay(U8G2_SSD1305_128X32_ADAFRUIT_F_HW_I2C &u8g2, AutoplayState &s, uint32_t now);

#endif
