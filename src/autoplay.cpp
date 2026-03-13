#include "autoplay.h"
#include <Arduino.h>

// Step sizes for octave 4
static const uint32_t autoStepSizes[12] = {
  51076057, 54113197, 57330935, 60740009,
  64351798, 68178683, 72232452, 76527617,
  81078186, 85899345, 91007186, 96418755
};

// Fur Elise
static const MelodyNote furEliseMelody[] = {
  {4,250},{3,250},{4,250},{3,250},{4,250},{11,250},{2,250},{0,250},
  {9,500},{0xFF,150},{0,250},{4,250},{9,250},
  {11,500},{0xFF,150},{4,250},{8,250},{11,250},
  {0,500},{0xFF,150},{0,250},{4,250},{0,250},
  {4,250},{3,250},{4,250},{3,250},{4,250},{11,250},{2,250},{0,250},
  {9,500},{0xFF,150},{0,250},{4,250},{9,250},
  {11,500},{0xFF,150},{4,250},{0,250},{11,250},
  {9,500},{0xFF,300}
};

// Super Mario
static const MelodyNote marioMelody[] = {
  {4,150},{4,150},{0xFF,150},{4,150},{0xFF,150},{0,150},{4,300},
  {7,300},{0xFF,300},{7,300},{0xFF,300},
  {0,300},{0xFF,150},{7,300},{0xFF,150},{4,300},{0xFF,150},
  {9,300},{11,300},{10,150},{9,300},
  {7,200},{4,200},{7,200},{9,300},{0xFF,150},
  {5,300},{7,300},{0xFF,150},{4,300},
  {0,300},{2,300},{11,300},{0xFF,300},
  {0,300},{0xFF,150},{7,300},{0xFF,150},{4,300},{0xFF,150},
  {9,300},{11,300},{10,150},{9,300},
  {7,200},{4,200},{7,200},{9,300},{0xFF,150},
  {5,300},{7,300},{0xFF,150},{4,300}
};

// Star Wars
static const MelodyNote imperialMelody[] = {
  {7,500},{0xFF,100},{7,500},{0xFF,100},{7,500},{0xFF,100},
  {3,350},{10,150},{7,500},{0xFF,100},
  {3,350},{10,150},{7,1000},{0xFF,200},
  {2,500},{0xFF,100},{2,500},{0xFF,100},{2,500},{0xFF,100},
  {3,350},{10,150},{6,500},{0xFF,100},
  {3,350},{10,150},{7,1000},{0xFF,200},
  {7,500},{0xFF,100},{7,350},{7,150},{7,500},{0xFF,100},
  {8,350},{4,150},{7,500},{0xFF,100},
  {3,350},{10,150},{7,1000},{0xFF,300}
};

const Melody melodies[MELODY_COUNT] = {
  {"FurElise", furEliseMelody,  sizeof(furEliseMelody) / sizeof(MelodyNote)},
  {"Mario",    marioMelody,     sizeof(marioMelody) / sizeof(MelodyNote)},
  {"Star Wars", imperialMelody,  sizeof(imperialMelody) / sizeof(MelodyNote)}
};

void autoplayInit(AutoplayState &s) {
  s.currentMelody = 0;
  s.noteIndex = 0;
  s.lastNoteTime = 0;
  s.playing = false;
}

void autoplayToggle(AutoplayState &s) {
  s.playing = !s.playing;
  s.noteIndex = 0;
  s.lastNoteTime = 0;
}

void autoplayNext(AutoplayState &s) {
  s.currentMelody = (s.currentMelody + 1) % MELODY_COUNT;
  s.noteIndex = 0;
  s.lastNoteTime = 0;
}

void autoplayUpdate(AutoplayState &s, volatile uint32_t* stepSizeArray, uint32_t now) {
  if (!s.playing) return;

  const Melody &m = melodies[s.currentMelody];

  if (s.lastNoteTime == 0) {
    s.lastNoteTime = now;
    // Play first note
    uint8_t n = m.notes[0].note;
    for (int i = 0; i < 12; i++)
      __atomic_store_n(&stepSizeArray[i], (uint32_t)0, __ATOMIC_RELAXED);
    if (n < 12)
      __atomic_store_n(&stepSizeArray[n], autoStepSizes[n], __ATOMIC_RELAXED);
    return;
  }

  uint32_t elapsed = now - s.lastNoteTime;
  if (elapsed >= m.notes[s.noteIndex].durationMs) {
    s.noteIndex++;
    if (s.noteIndex >= m.length) {
      s.noteIndex = 0; // loop
    }
    s.lastNoteTime = now;

    // Clear all local voices, then set the current note
    for (int i = 0; i < 12; i++)
      __atomic_store_n(&stepSizeArray[i], (uint32_t)0, __ATOMIC_RELAXED);

    uint8_t n = m.notes[s.noteIndex].note;
    if (n < 12)
      __atomic_store_n(&stepSizeArray[n], autoStepSizes[n], __ATOMIC_RELAXED);
  }
}

// Scrolling bar animation inspired by music players
void autoplayDrawDisplay(U8G2_SSD1305_128X32_ADAFRUIT_F_HW_I2C &u8g2, AutoplayState &s, uint32_t now) {
  u8g2.clearBuffer();
  u8g2.setFont(u8g2_font_ncenB08_tr);

  const Melody &m = melodies[s.currentMelody];

  // Title bar
  u8g2.drawStr(2, 10, m.name);

  if (!s.playing) {
    u8g2.drawStr(60, 10, "[Paused]");
    // Draw play icon (triangle)
    u8g2.drawTriangle(58, 18, 58, 30, 70, 24);
    u8g2.sendBuffer();
    return;
  }

  // Progress bar background
  u8g2.drawFrame(2, 14, 124, 6);
  uint16_t progress = ((uint32_t)s.noteIndex * 124) / m.length;
  if (progress > 0) u8g2.drawBox(2, 14, progress, 6);

  // Animated equaliser bars (8 bars)
  uint16_t seed = now / 80;
  for (int i = 0; i < 8; i++) {
    uint8_t h = 3 + ((seed + i * 37) ^ (seed >> 2)) % 9;
    if (h > 10) h = 10;
    uint8_t x = 4 + i * 15;
    u8g2.drawBox(x, 32 - h, 10, h);
  }

  // Note indicator
  uint8_t n = m.notes[s.noteIndex].note;
  if (n < 12) {
    static const char* names[] = {"C","C#","D","D#","E","F","F#","G","G#","A","A#","B"};
    u8g2.drawStr(100, 10, names[n]);
  }
}
