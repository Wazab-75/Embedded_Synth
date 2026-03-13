#include <Arduino.h>
#include <U8g2lib.h>
#include <bitset>
#include <STM32FreeRTOS.h>
#include <ES_CAN.h>
#include "simon_game.h"

class Knob {
  private:
    volatile int32_t rotation;
    int32_t minimum;
    int32_t maximum;
    uint8_t prevAB;

  public:
    Knob(int32_t min, int32_t max, int32_t initial)
      : rotation(initial), minimum(min), maximum(max), prevAB(0b00) {}

    void setLimits(int32_t min, int32_t max) {
      minimum = min;
      maximum = max;
      int32_t current = __atomic_load_n(&rotation, __ATOMIC_RELAXED);
      if (current < min) __atomic_store_n(&rotation, min, __ATOMIC_RELAXED);
      if (current > max) __atomic_store_n(&rotation, max, __ATOMIC_RELAXED);
    }

    void update(bool inputA, bool inputB) {
      uint8_t currAB = (inputB << 1) | inputA;
      int32_t delta = 0;
      if      (prevAB == 0b00 && currAB == 0b01) delta =  1;
      else if (prevAB == 0b11 && currAB == 0b10) delta =  1;
      else if (prevAB == 0b10 && currAB == 0b11) delta = -1;
      else if (prevAB == 0b01 && currAB == 0b00) delta = -1;
      prevAB = currAB;

      int32_t newRotation = __atomic_load_n(&rotation, __ATOMIC_RELAXED) + delta;
      if (newRotation < minimum) newRotation = minimum;
      if (newRotation > maximum) newRotation = maximum;
      __atomic_store_n(&rotation, newRotation, __ATOMIC_RELAXED);
    }

    int32_t getRotation() {
      return __atomic_load_n(&rotation, __ATOMIC_RELAXED);
    }
};

// Waveform selection
enum Waveform { SAWTOOTH, SQUARE, TRIANGLE, WAVEFORM_COUNT };
const char* waveformNames[] = { "Saw", "Sqr", "Tri" };
volatile uint8_t currentWaveform = SAWTOOTH;

// Reverb
volatile bool reverbEnabled = false;
#define FX_BUF_SIZE 4096
#define FX_BUF_MASK (FX_BUF_SIZE - 1)
int16_t fxBuffer[FX_BUF_SIZE] = {0};
uint16_t fxWriteIdx = 0;

// Voice slots: 0-11 local, 12-23 remote (CAN)
#define MAX_VOICES 24
const uint32_t interval = 100;
volatile uint32_t stepSizeArray[MAX_VOICES] = {0};
volatile uint8_t g_activeVoices = 0;
volatile uint8_t globalEvent[3] = {'-', '-', '-'}; 
volatile uint16_t remoteKeyMatrix = 0xFFF;
volatile const char* currentNote = "";
QueueHandle_t msgInQ;
QueueHandle_t msgOutQ;
SemaphoreHandle_t CAN_TX_Semaphore;
volatile int32_t masterVolume = 8;
volatile int32_t attackTime = 0;

Knob knob3(0, 8, 8);     // Volume
Knob knob0(1, 8, 4);     // Octave (1-8)

SimonGame simonGame;
volatile bool simonMode = false;


// Multi-module state
volatile bool westDetect = false;
volatile bool eastDetect = false;
volatile bool isConnected = false;

struct {
  std::bitset<32> inputs;
  uint8_t RX_Message[8];
  SemaphoreHandle_t mutex;
} sysState;

// Pin definitions
const int RA0_PIN = D3;
const int RA1_PIN = D6;
const int RA2_PIN = D12;
const int REN_PIN = A5;

const int C0_PIN = A2;
const int C1_PIN = D9;
const int C2_PIN = A6;
const int C3_PIN = D1;
const int OUT_PIN = D11;

const int OUTL_PIN = A4;
const int OUTR_PIN = A3;

const int JOYY_PIN = A0;
const int JOYX_PIN = A1;

const int KNOB_MODE = 2;
const int DEN_BIT = 3;
const int DRST_BIT = 4;
const int HKOW_BIT = 5;
const int HKOE_BIT = 6;

U8G2_SSD1305_128X32_ADAFRUIT_F_HW_I2C u8g2(U8G2_R0);
HardwareTimer sampleTimer(TIM1);

void sampleISR() {
  static uint32_t phaseAccs[MAX_VOICES] = {0};

  uint8_t waveform = __atomic_load_n(&currentWaveform, __ATOMIC_RELAXED);
  int32_t Vout = 0;
  uint8_t activeVoices = 0;

  for (int i = 0; i < MAX_VOICES; i++) {
    uint32_t stepSize = __atomic_load_n(&stepSizeArray[i], __ATOMIC_RELAXED);
    
    if (stepSize == 0) continue;
    
    activeVoices++;
    phaseAccs[i] += stepSize;

    int32_t sample;
    switch (waveform) {
      case SQUARE:
        sample = (phaseAccs[i] >> 31) ? 127 : -128;
        break;
      case TRIANGLE:
        sample = (phaseAccs[i] >> 23) < 128
               ? (int32_t)(phaseAccs[i] >> 23) - 64
               : 191 - (int32_t)(phaseAccs[i] >> 23);
        break;
      case SAWTOOTH:
      default:
        sample = (phaseAccs[i] >> 24) - 128;
        break;
    }
    Vout += sample;
  }

  if (activeVoices > 1) Vout /= activeVoices;
  g_activeVoices = activeVoices;

  if (__atomic_load_n(&reverbEnabled, __ATOMIC_RELAXED)) {
    int32_t reverb = 0;
    reverb += fxBuffer[(fxWriteIdx - 1103) & FX_BUF_MASK] >> 1;
    reverb += fxBuffer[(fxWriteIdx - 1637) & FX_BUF_MASK] >> 2;
    reverb += fxBuffer[(fxWriteIdx - 2267) & FX_BUF_MASK] >> 3;
    reverb += fxBuffer[(fxWriteIdx - 3251) & FX_BUF_MASK] >> 4;
    fxBuffer[fxWriteIdx & FX_BUF_MASK] = (int16_t)Vout;
    Vout = constrain(Vout + reverb, -128, 127);
  } else {
    fxBuffer[fxWriteIdx & FX_BUF_MASK] = (int16_t)Vout;
  }
  fxWriteIdx = (fxWriteIdx + 1) & FX_BUF_MASK;

  Vout = constrain(Vout, -128, 127);
  int32_t currentVol = __atomic_load_n(&masterVolume, __ATOMIC_RELAXED);
  
  if (currentVol == 0) {
    Vout = 0; 
  } else {
    Vout = Vout >> (8 - currentVol); 
  }
  analogWrite(OUTR_PIN, Vout + 128);
}

void setOutMuxBit(const uint8_t bitIdx, const bool value) {
  digitalWrite(REN_PIN, LOW);
  digitalWrite(RA0_PIN, bitIdx & 0x01);
  digitalWrite(RA1_PIN, bitIdx & 0x02);
  digitalWrite(RA2_PIN, bitIdx & 0x04);
  digitalWrite(OUT_PIN, value);
  digitalWrite(REN_PIN, HIGH);
  delayMicroseconds(2);
  digitalWrite(REN_PIN, LOW);
}

void setRow(uint8_t rowIdx);
void scanKeysTask(void * pvParameters);
void decodeTask(void * pvParameters);
void CAN_TX_Task(void * pvParameters);
void CAN_RX_ISR(void);
void CAN_TX_ISR(void);

void setup() {
  pinMode(RA0_PIN, OUTPUT);
  pinMode(RA1_PIN, OUTPUT);
  pinMode(RA2_PIN, OUTPUT);
  pinMode(REN_PIN, OUTPUT);
  pinMode(OUT_PIN, OUTPUT);
  pinMode(OUTL_PIN, OUTPUT);
  pinMode(OUTR_PIN, OUTPUT);
  pinMode(LED_BUILTIN, OUTPUT);

  pinMode(C0_PIN, INPUT);
  pinMode(C1_PIN, INPUT);
  pinMode(C2_PIN, INPUT);
  pinMode(C3_PIN, INPUT);
  pinMode(JOYX_PIN, INPUT);
  pinMode(JOYY_PIN, INPUT);

  // Display init
  setOutMuxBit(DRST_BIT, LOW);
  delayMicroseconds(2);
  setOutMuxBit(DRST_BIT, HIGH);
  u8g2.begin();
  setOutMuxBit(DEN_BIT, HIGH);
  setOutMuxBit(KNOB_MODE, HIGH);

  sysState.mutex = xSemaphoreCreateMutex();
  msgInQ = xQueueCreate(36, 8);
  msgOutQ = xQueueCreate(36, 8);

  // Auto-detect neighbours via handshake, use loopback if standalone
  setOutMuxBit(HKOW_BIT, HIGH);
  setOutMuxBit(HKOE_BIT, HIGH);
  delay(10);
  setRow(5); delayMicroseconds(3);
  bool bootWestDetect = !digitalRead(C3_PIN);
  setRow(6); delayMicroseconds(3);
  bool bootEastDetect = !digitalRead(C3_PIN);

  CAN_Init(!(bootWestDetect || bootEastDetect));
  CAN_RegisterRX_ISR(CAN_RX_ISR);
  CAN_RegisterTX_ISR(CAN_TX_ISR);
  setCANFilter(0x123, 0x7ff);
  CAN_TX_Semaphore = xSemaphoreCreateCounting(3, 3);
  CAN_Start();

  Serial.begin(9600);

  sampleTimer.setOverflow(22000, HERTZ_FORMAT);
  sampleTimer.attachInterrupt(sampleISR);
  sampleTimer.resume();

  TaskHandle_t scanKeysHandle = NULL;
  xTaskCreate(scanKeysTask, "scanKeys", 64, NULL, 1, &scanKeysHandle);

  TaskHandle_t decodeHandle = NULL;
  xTaskCreate(decodeTask, "decode", 64, NULL, 2, &decodeHandle);

  TaskHandle_t canTxHandle = NULL;
  xTaskCreate(CAN_TX_Task, "CAN_TX", 64, NULL, 2, &canTxHandle);

  vTaskStartScheduler();
}

void CAN_RX_ISR (void) {
	uint8_t RX_Message_ISR[8];
	uint32_t ID;
	CAN_RX(ID, RX_Message_ISR);
	xQueueSendFromISR(msgInQ, RX_Message_ISR, NULL);
}

void CAN_TX_ISR (void) {
	xSemaphoreGiveFromISR(CAN_TX_Semaphore, NULL);
}

void CAN_TX_Task (void * pvParameters) {
	uint8_t msgOut[8];
	while (1) {
		xQueueReceive(msgOutQ, msgOut, portMAX_DELAY);
		xSemaphoreTake(CAN_TX_Semaphore, portMAX_DELAY);
		CAN_TX(0x123, msgOut);
	}
}

void setRow(uint8_t rowIdx) {
  std::bitset<3> rowBits(rowIdx);
  digitalWrite(REN_PIN, LOW);
  digitalWrite(RA0_PIN, rowBits[0]);
  digitalWrite(RA1_PIN, rowBits[1]);
  digitalWrite(RA2_PIN, rowBits[2]);
  digitalWrite(REN_PIN, HIGH);
}

std::bitset<4> readCols() {
  std::bitset<4> result;
  result[0] = digitalRead(C0_PIN);
  result[1] = digitalRead(C1_PIN);
  result[2] = digitalRead(C2_PIN);
  result[3] = digitalRead(C3_PIN);
  return result;
}

const uint32_t stepSizes[] = {
  51076057, 54113197, 57330935, 60740009,  // C4, C#4, D4, D#4
  64351798, 68178683, 72232452, 76527617,  // E4, F4, F#4, G4
  81078186, 85899345, 91007186, 96418755   // G#4, A4, A#4, B4
};

const char* noteNames[] = {
  "C4", "C#", "D4", "D#", "E4", "F4", "F#", "G4", "G#", "A4", "A#", "B4"
};

void decodeTask(void * pvParameters) {
  while (1) {
    uint8_t localMsg[8];
    xQueueReceive(msgInQ, localMsg, portMAX_DELAY);

    xSemaphoreTake(sysState.mutex, portMAX_DELAY);
    memcpy(sysState.RX_Message, localMsg, 8);
    xSemaphoreGive(sysState.mutex);

    // Skip looped-back messages in standalone mode
    if (!__atomic_load_n(&isConnected, __ATOMIC_RELAXED)) continue;

    uint8_t type   = localMsg[0];
    uint8_t octave = localMsg[1];
    uint8_t note   = localMsg[2];

    __atomic_store_n(&globalEvent[0], type, __ATOMIC_RELAXED);
    __atomic_store_n(&globalEvent[1], octave, __ATOMIC_RELAXED);
    __atomic_store_n(&globalEvent[2], note, __ATOMIC_RELAXED);

    if (type == 'V') {
      __atomic_store_n(&masterVolume, octave, __ATOMIC_RELAXED);
      continue; 
    }

    if (note >= 12) continue;
    uint8_t slot = note + 12;

    if (type == 'R') {
      __atomic_store_n(&stepSizeArray[slot], (uint32_t)0, __ATOMIC_RELAXED);
      __atomic_or_fetch(&remoteKeyMatrix, (1 << note), __ATOMIC_RELAXED);
    } else if (type == 'P') {
      uint32_t stepSize = stepSizes[note];
      if (octave > 4) stepSize <<= (octave - 4);
      else if (octave < 4) stepSize >>= (4 - octave);
      __atomic_store_n(&stepSizeArray[slot], stepSize, __ATOMIC_RELAXED);
      currentNote = noteNames[note];  
      __atomic_and_fetch(&remoteKeyMatrix, ~(1 << note), __ATOMIC_RELAXED);
    } 
  }
}

void scanKeysTask(void * pvParameters) {
  const TickType_t xFrequency = 20 / portTICK_PERIOD_MS;
  TickType_t xLastWakeTime = xTaskGetTickCount();
  std::bitset<12> prevKeys(0xFFF);
  bool prevKnob3Press = true;
  bool prevKnob2Press = true;
  bool prevKnob1Press = true;
  bool prevSimonKeys[SIMON_NOTE_COUNT] = {true, true, true, true};

  while (1) {
    vTaskDelayUntil(&xLastWakeTime, xFrequency);

    // Scan all 7 rows (keys + knobs + handshake)
    for (int i = 0; i < 7; i++) {
      digitalWrite(OUT_PIN, HIGH);
      setRow(i);
      delayMicroseconds(3);
      std::bitset<4> cols = readCols();
      xSemaphoreTake(sysState.mutex, portMAX_DELAY);
      for (int j = 0; j < 4; j++)
        sysState.inputs[i * 4 + j] = cols[j];
      xSemaphoreGive(sysState.mutex);
    }

    // Knob rotation updates
    int32_t prevVolume = __atomic_load_n(&masterVolume, __ATOMIC_RELAXED);
    knob3.update(sysState.inputs[12], sysState.inputs[13]);
    knob0.update(sysState.inputs[18], sysState.inputs[19]);

    // Handshake detect (active low)
    bool west = !sysState.inputs[23];
    bool east = !sysState.inputs[27];
    __atomic_store_n(&westDetect, west, __ATOMIC_RELAXED);
    __atomic_store_n(&eastDetect, east, __ATOMIC_RELAXED);
    __atomic_store_n(&isConnected, west || east, __ATOMIC_RELAXED);

    // Knob 3 switch — cycle waveform
    if (!west) {
      int32_t currentVolume = knob3.getRotation();
      __atomic_store_n(&masterVolume, currentVolume, __ATOMIC_RELAXED);

      if (currentVolume != prevVolume) {
        uint8_t TX_Message[8] = {0};
        TX_Message[0] = 'V'; 
        TX_Message[1] = currentVolume;
        xQueueSend(msgOutQ, TX_Message, portMAX_DELAY);
      }
    } else {
      __atomic_store_n(&attackTime, knob3.getRotation(), __ATOMIC_RELAXED);
    }

    // Knob 3 switch - cycle waveform
    bool currKnob3Press = sysState.inputs[21];
    if (!currKnob3Press && prevKnob3Press) {
      uint8_t next = (__atomic_load_n(&currentWaveform, __ATOMIC_RELAXED) + 1) % WAVEFORM_COUNT;
      __atomic_store_n(&currentWaveform, next, __ATOMIC_RELAXED);
    }
    prevKnob3Press = currKnob3Press;

    // Knob 2 switch — toggle reverb
    bool currKnob2Press = sysState.inputs[20];
    if (!currKnob2Press && prevKnob2Press) {
      __atomic_store_n(&reverbEnabled, !__atomic_load_n(&reverbEnabled, __ATOMIC_RELAXED), __ATOMIC_RELAXED);
    }
    prevKnob2Press = currKnob2Press;

    // Knob 1 switch — toggle simon mode
    bool currKnob1Press = sysState.inputs[25];
    if (!currKnob1Press && prevKnob1Press) {
      bool next = !__atomic_load_n(&simonMode, __ATOMIC_RELAXED);
      __atomic_store_n(&simonMode, next, __ATOMIC_RELAXED);
      if (next) simonInit(simonGame);
    }
    prevKnob1Press = currKnob1Press;

    // Simon game input
    if (__atomic_load_n(&simonMode, __ATOMIC_RELAXED)) {
      uint32_t now = millis();
      for (int i = 0; i < SIMON_NOTE_COUNT; i++) {
        bool currKey = sysState.inputs[simonKeyMap[i]];
        if (!currKey && prevSimonKeys[i])
          simonHandleKeyPress(simonGame, i, now);
        prevSimonKeys[i] = currKey;
      }
    }

    // Process keys: send CAN messages and play locally + introduce offset
    xSemaphoreTake(sysState.mutex, portMAX_DELAY);
    uint8_t octave = knob0.getRotation();
    if (__atomic_load_n(&westDetect, __ATOMIC_RELAXED)) {
      octave += 1;
    }

    for (int i = 0; i < 12; i++) {
      bool currKey = sysState.inputs[i];
      if (currKey != prevKeys[i]) {
        uint8_t TX_Message[8] = {0};
        if (!currKey) { 
          TX_Message[0] = 'P';
          currentNote = noteNames[i]; 
        } else { 
          TX_Message[0] = 'R';
        }
        TX_Message[1] = octave;
        TX_Message[2] = i;
        __atomic_store_n(&globalEvent[0], TX_Message[0], __ATOMIC_RELAXED);
        __atomic_store_n(&globalEvent[1], TX_Message[1], __ATOMIC_RELAXED);
        __atomic_store_n(&globalEvent[2], TX_Message[2], __ATOMIC_RELAXED);

        xQueueSend(msgOutQ, TX_Message, portMAX_DELAY);
      }
      prevKeys[i] = currKey;
    }

    // Local playback (slots 0-11), remote via decodeTask (slots 12-23)
    for (int i = 0; i < 12; i++) {
      if (sysState.inputs[i] == 0) {
        uint32_t stepSize = stepSizes[i];
        if (octave > 4) stepSize <<= (octave - 4);
        else if (octave < 4) stepSize >>= (4 - octave);
        __atomic_store_n(&stepSizeArray[i], stepSize, __ATOMIC_RELAXED);
      } else {
        __atomic_store_n(&stepSizeArray[i], (uint32_t)0, __ATOMIC_RELAXED);
      }
    }
    xSemaphoreGive(sysState.mutex);
  }
}
void loop() {
  static uint32_t next = millis();
  while (millis() < next);
  next += interval;

  if (__atomic_load_n(&simonMode, __ATOMIC_RELAXED)) {
    simonUpdate(simonGame, millis());
    simonDrawDisplay(u8g2, simonGame);
    u8g2.sendBuffer();
  } else {
    u8g2.clearBuffer();
    u8g2.setFont(u8g2_font_ncenB08_tr);

    xSemaphoreTake(sysState.mutex, portMAX_DELAY);
    uint16_t localMatrix = sysState.inputs.to_ulong() & 0xFFF;
    uint16_t unifiedMatrix = localMatrix & __atomic_load_n(&remoteKeyMatrix, __ATOMIC_RELAXED);
    
    u8g2.setCursor(2, 10);
    u8g2.print(unifiedMatrix, HEX); 

    u8g2.setCursor(2, 20);
    u8g2.print((char)__atomic_load_n(&globalEvent[0], __ATOMIC_RELAXED)); 
    u8g2.print(__atomic_load_n(&globalEvent[1], __ATOMIC_RELAXED));       
    if (__atomic_load_n(&globalEvent[0], __ATOMIC_RELAXED) != 'V') {
      u8g2.print(__atomic_load_n(&globalEvent[2], __ATOMIC_RELAXED)); 
    }
    xSemaphoreGive(sysState.mutex);

    if (currentNote[0] != '\0') {
      u8g2.drawStr(2, 30, (const char*)currentNote);
    }

    if (__atomic_load_n(&g_activeVoices, __ATOMIC_RELAXED) > 0) {
      u8g2.drawStr(2, 30, (const char*)currentNote);
    }
    
    // Waveform (Saw/Sqr/Tri)
    u8g2.drawStr(22, 30, waveformNames[__atomic_load_n(&currentWaveform, __ATOMIC_RELAXED)]);
    
    // Reverb Status
    if (__atomic_load_n(&reverbEnabled, __ATOMIC_RELAXED)) {
      u8g2.drawStr(44, 30, "Rv");
    }
    
    // Octave Pitch
    u8g2.setCursor(60, 30);
    u8g2.print("O");
    u8g2.print(knob0.getRotation());
    
    // CAN Topology Identifier
    if (__atomic_load_n(&isConnected, __ATOMIC_RELAXED)) {
      u8g2.drawStr(80, 30, __atomic_load_n(&eastDetect, __ATOMIC_RELAXED) ? "TX" : "RX");
    }
    
    // Master Volume
    u8g2.setCursor(96, 30);
    u8g2.print("V");
    u8g2.print(__atomic_load_n(&masterVolume, __ATOMIC_RELAXED));

    // Hardware transmission: Flushes the memory buffer to the physical OLED
    u8g2.sendBuffer(); 
  } 

  digitalToggle(LED_BUILTIN);
}
