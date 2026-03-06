#include <Arduino.h>
#include <U8g2lib.h>
#include <bitset>
#include <STM32FreeRTOS.h>
#include <ES_CAN.h>
#include "simon_game.h"

// Implemented : Waveform selection and Volume control with knob 3
// Polyphony + Reverbe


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

//Waveform selection
  enum Waveform { SAWTOOTH, SQUARE, TRIANGLE, WAVEFORM_COUNT };
  const char* waveformNames[] = { "Saw", "Sqr", "Tri" };
  volatile uint8_t currentWaveform = SAWTOOTH;

//Reverb toggle (knob 2 click)
  volatile bool reverbEnabled = false;

//Delay/reverb buffer (4096 samples = ~186ms at 22kHz)
  #define FX_BUF_SIZE 4096
  #define FX_BUF_MASK (FX_BUF_SIZE - 1)
  int16_t fxBuffer[FX_BUF_SIZE] = {0};
  uint16_t fxWriteIdx = 0;

//Constants
  const uint32_t interval = 100; //Display update interval
  volatile uint32_t stepSizeArray[12] = {0};
  volatile const char* currentNote = "";
  QueueHandle_t msgInQ;
  QueueHandle_t msgOutQ;
  SemaphoreHandle_t CAN_TX_Semaphore;

  Knob knob3(0, 8, 8);

  // Simon game state
  SimonGame simonGame;
  volatile bool simonMode = false;  // false = synth display, true = simon display

  struct {
    std::bitset<32> inputs;
    uint8_t RX_Message[8];
    SemaphoreHandle_t mutex;
  } sysState;

//Pin definitions
  //Row select and enable
  const int RA0_PIN = D3;
  const int RA1_PIN = D6;
  const int RA2_PIN = D12;
  const int REN_PIN = A5;

  //Matrix input and output
  const int C0_PIN = A2;
  const int C1_PIN = D9;
  const int C2_PIN = A6;
  const int C3_PIN = D1;
  const int OUT_PIN = D11;

  //Audio analogue out
  const int OUTL_PIN = A4;
  const int OUTR_PIN = A3;

  //Joystick analogue in
  const int JOYY_PIN = A0;
  const int JOYX_PIN = A1;

  //Output multiplexer bits
  const int KNOB_MODE = 2;
  const int DEN_BIT = 3;
  const int DRST_BIT = 4;
  const int HKOW_BIT = 5;
  const int HKOE_BIT = 6;

//Display driver object
U8G2_SSD1305_128X32_ADAFRUIT_F_HW_I2C u8g2(U8G2_R0);
HardwareTimer sampleTimer(TIM1);

void sampleISR() {
  static uint32_t phaseAccs[12] = {0};

  uint8_t waveform = __atomic_load_n(&currentWaveform, __ATOMIC_RELAXED);
  int32_t Vout = 0;
  uint8_t activeVoices = 0;

  for (int i = 0; i < 12; i++) {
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

  // Divide by number of active voices to keep amplitude constant
  if (activeVoices > 1) Vout /= activeVoices;

  // Apply reverb if enabled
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

  if      (Vout >  127) Vout =  127;
  else if (Vout < -128) Vout = -128;

  Vout = Vout >> (8 - knob3.getRotation());
  analogWrite(OUTR_PIN, Vout + 128);
}

//Function to set outputs using key matrix
void setOutMuxBit(const uint8_t bitIdx, const bool value) {
      digitalWrite(REN_PIN,LOW);
      digitalWrite(RA0_PIN, bitIdx & 0x01);
      digitalWrite(RA1_PIN, bitIdx & 0x02);
      digitalWrite(RA2_PIN, bitIdx & 0x04);
      digitalWrite(OUT_PIN,value);
      digitalWrite(REN_PIN,HIGH);
      delayMicroseconds(2);
      digitalWrite(REN_PIN,LOW);
}

void scanKeysTask(void * pvParameters);
void decodeTask(void * pvParameters);
void CAN_TX_Task(void * pvParameters);
void CAN_RX_ISR(void);
void CAN_TX_ISR(void);

void setup() {
  // put your setup code here, to run once:

  //Set pin directions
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

  //Initialise display
  setOutMuxBit(DRST_BIT, LOW);  //Assert display logic reset
  delayMicroseconds(2);
  setOutMuxBit(DRST_BIT, HIGH);  //Release display logic reset
  u8g2.begin();
  setOutMuxBit(DEN_BIT, HIGH);  //Enable display power supply
  setOutMuxBit(KNOB_MODE, HIGH);  //Read knobs through key matrix

  sysState.mutex = xSemaphoreCreateMutex();

  // Initialise message queues
  msgInQ = xQueueCreate(36,8);
  msgOutQ = xQueueCreate(36,8);

  //Initialise CAN
  CAN_Init(true);
  CAN_RegisterRX_ISR(CAN_RX_ISR);
  CAN_RegisterTX_ISR(CAN_TX_ISR);
  setCANFilter(0x123,0x7ff);
  CAN_TX_Semaphore = xSemaphoreCreateCounting(3,3);
  CAN_Start();

  //Initialise UART
  Serial.begin(9600);
  Serial.println("Hello World");

  //Initialise sample timer
  sampleTimer.setOverflow(22000, HERTZ_FORMAT);
  sampleTimer.attachInterrupt(sampleISR);
  sampleTimer.resume();

  TaskHandle_t scanKeysHandle = NULL;
  xTaskCreate(
    scanKeysTask,		/* Function that implements the task */
    "scanKeys",		  /* Text name for the task */
    64,      		    /* Stack size in words, not bytes */
    NULL,			      /* Parameter passed into the task */
    1,			        /* Task priority */
    &scanKeysHandle /* Pointer to store the task handle */
  );

  TaskHandle_t decodeHandle = NULL;
  xTaskCreate(
    decodeTask,       /* Function that implements the task */
    "decode",         /* Text name for the task */
    64,               /* Stack size in words, not bytes */
    NULL,             /* Parameter passed into the task */
    2,                /* Task priority */
    &decodeHandle     /* Pointer to store the task handle */
  );

  TaskHandle_t canTxHandle = NULL;
  xTaskCreate(
    CAN_TX_Task,      /* Function that implements the task */
    "CAN_TX",         /* Text name for the task */
    64,               /* Stack size in words, not bytes */
    NULL,             /* Parameter passed into the task */
    2,                /* Task priority */
    &canTxHandle      /* Pointer to store the task handle */
  );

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

void setRow(uint8_t rowIdx){
  std::bitset<3> rowBits = std::bitset<3>(rowIdx);
  digitalWrite(REN_PIN, LOW);

  digitalWrite(RA0_PIN, rowBits[0]);
  digitalWrite(RA1_PIN, rowBits[1]);
  digitalWrite(RA2_PIN, rowBits[2]);
  digitalWrite(REN_PIN, HIGH);
}

std::bitset<4> readCols(){
  std::bitset<4> result;

  result[0] = digitalRead(C0_PIN);
  result[1] = digitalRead(C1_PIN);
  result[2] = digitalRead(C2_PIN);
  result[3] = digitalRead(C3_PIN);
  return result;
}

const uint32_t stepSizes [] = {
    51076057,  // C4  (261.63 Hz)
    54113197,  // C#4 (277.18 Hz)
    57330935,  // D4  (293.66 Hz)
    60740009,  // D#4 (311.13 Hz)
    64351798,  // E4  (329.63 Hz)
    68178683,  // F4  (349.23 Hz)
    72232452,  // F#4 (369.99 Hz)
    76527617,  // G4  (392.00 Hz)
    81078186,  // G#4 (415.30 Hz)
    85899345,  // A4  (440.00 Hz)
    91007186,  // A#4 (466.16 Hz)
    96418755   // B4  (493.88 Hz)
};

// list of music notes
const char* noteNames[] = {
    "C4", "C#", "D4", "D#", "E4", "F4", "F#", "G4", "G#", "A4", "A#", "B4"
};

void decodeTask(void * pvParameters) {
  while(1){
    uint8_t localMsg[8];
    xQueueReceive(msgInQ, localMsg, portMAX_DELAY);

    xSemaphoreTake(sysState.mutex, portMAX_DELAY);
    memcpy(sysState.RX_Message, localMsg, 8);
    xSemaphoreGive(sysState.mutex);

    uint8_t type = localMsg[0];
    uint8_t octave = localMsg[1];
    uint8_t note = localMsg[2];

    if (note < 12) {
      if (type == 'R') {
        __atomic_store_n(&stepSizeArray[note], (uint32_t)0, __ATOMIC_RELAXED);
      } else if (type == 'P') {
        uint32_t stepSize = stepSizes[note];
        if (octave > 4) stepSize <<= (octave - 4);
        else if (octave < 4) stepSize >>= (4 - octave);
        __atomic_store_n(&stepSizeArray[note], stepSize, __ATOMIC_RELAXED);
      }
    }
  }
}

void scanKeysTask(void * pvParameters) {
  const TickType_t xFrequency = 20/portTICK_PERIOD_MS;
  TickType_t xLastWakeTime = xTaskGetTickCount();
  std::bitset<12> prevKeys(0xFFF); // all keys released initially (active low)
  bool prevKnob3Press = true;       // active low, so true = released
  bool prevKnob2Press = true;
  bool prevKnob0Press = true;
  bool prevSimonKeys[SIMON_NOTE_COUNT] = {true, true, true, true};

  while(1){
    vTaskDelayUntil( &xLastWakeTime, xFrequency );

    for(int i = 0; i < 7; i++){
      setRow(i);
      delayMicroseconds(3);
      std::bitset<4> cols = readCols();
      xSemaphoreTake(sysState.mutex, portMAX_DELAY);
      sysState.inputs[i*4]   = cols[0];
      sysState.inputs[i*4+1] = cols[1];
      sysState.inputs[i*4+2] = cols[2];
      sysState.inputs[i*4+3] = cols[3];
      xSemaphoreGive(sysState.mutex);
    }

    // Update knob 3: A = row3 col0 (bit 12), B = row3 col1 (bit 13)
    knob3.update(sysState.inputs[12], sysState.inputs[13]);

    // Knob 3 switch: row5 col1 = bit 21 — cycle waveform on press
    bool currKnob3Press = sysState.inputs[21];
    if (!currKnob3Press && prevKnob3Press) {
      uint8_t next = (__atomic_load_n(&currentWaveform, __ATOMIC_RELAXED) + 1) % WAVEFORM_COUNT;
      __atomic_store_n(&currentWaveform, next, __ATOMIC_RELAXED);
    }
    prevKnob3Press = currKnob3Press;

    // Knob 2 switch: row5 col0 = bit 20 — toggle reverb on press
    bool currKnob2Press = sysState.inputs[20];
    if (!currKnob2Press && prevKnob2Press) {
      bool next = !__atomic_load_n(&reverbEnabled, __ATOMIC_RELAXED);
      __atomic_store_n(&reverbEnabled, next, __ATOMIC_RELAXED);
    }
    prevKnob2Press = currKnob2Press;

    // Knob 1 switch: row6 col1 = bit 25 — toggle simon mode
    bool currKnob0Press = sysState.inputs[25];
    if (!currKnob0Press && prevKnob0Press) {
      bool next = !__atomic_load_n(&simonMode, __ATOMIC_RELAXED);
      __atomic_store_n(&simonMode, next, __ATOMIC_RELAXED);
      if (next) simonInit(simonGame);
    }
    prevKnob0Press = currKnob0Press;

    // Simon game key input (rightmost 4 white keys: F=5, G=7, A=9, B=11)
    if (__atomic_load_n(&simonMode, __ATOMIC_RELAXED)) {
      uint32_t now = millis();
      for (int i = 0; i < SIMON_NOTE_COUNT; i++) {
        bool currKey = sysState.inputs[simonKeyMap[i]];
        if (!currKey && prevSimonKeys[i]) {
          simonHandleKeyPress(simonGame, i, now);
        }
        prevSimonKeys[i] = currKey;
      }
    }

    xSemaphoreTake(sysState.mutex, portMAX_DELAY);

    // Detect key state changes and send CAN message
    uint8_t octave = 4;
    for(int i = 0; i < 12; i++){
      bool currKey = sysState.inputs[i];
      bool prevKey = prevKeys[i];
      if (currKey != prevKey) {
        uint8_t TX_Message[8] = {0};
        if (currKey == 0) {
          TX_Message[0] = 'P';
        } else {
          TX_Message[0] = 'R';
        }
        TX_Message[1] = octave;
        TX_Message[2] = i;
        xQueueSend(msgOutQ, TX_Message, portMAX_DELAY);
      }
      prevKeys[i] = currKey;
    }

    currentNote = "";
    for(int i = 0; i < 12; i++){
      if(sysState.inputs[i] == 0){
        __atomic_store_n(&stepSizeArray[i], stepSizes[i], __ATOMIC_RELAXED);
        currentNote = noteNames[i]; // display last pressed
      } else {
        __atomic_store_n(&stepSizeArray[i], (uint32_t)0, __ATOMIC_RELAXED);
      }
    }
    xSemaphoreGive(sysState.mutex);
  }
}

void loop() {
  static uint32_t next = millis();

  while (millis() < next);  //Wait for next interval

  next += interval;

  //Update display
  if (__atomic_load_n(&simonMode, __ATOMIC_RELAXED)) {
    simonUpdate(simonGame, millis());
    simonDrawDisplay(u8g2, simonGame);
    u8g2.sendBuffer();
  } else {
    u8g2.clearBuffer();         // clear the internal memory
    u8g2.setFont(u8g2_font_ncenB08_tr); // choose a suitable font

    // Row 1 (y=10): hex key inputs
    u8g2.setCursor(2,10);
    xSemaphoreTake(sysState.mutex, portMAX_DELAY);
    u8g2.print(sysState.inputs.to_ulong() & 0xFFF, HEX);
    // Row 2 (y=20): RX message
    u8g2.setCursor(2,20);
    u8g2.print((char) sysState.RX_Message[0]);
    u8g2.print(sysState.RX_Message[1]);
    u8g2.print(sysState.RX_Message[2]);
    xSemaphoreGive(sysState.mutex);

    // Row 3 (y=30): note | waveform | effect | volume
    u8g2.drawStr(2,  30, (const char*)currentNote);
    u8g2.drawStr(30, 30, waveformNames[__atomic_load_n(&currentWaveform, __ATOMIC_RELAXED)]);
    if (__atomic_load_n(&reverbEnabled, __ATOMIC_RELAXED)) u8g2.drawStr(60, 30, "Rev");
    u8g2.setCursor(96, 30);
    u8g2.print("Vol:");
    u8g2.print(knob3.getRotation());
    u8g2.sendBuffer();          // transfer internal memory to the display
  }

  //Toggle LED
  digitalToggle(LED_BUILTIN);
}