#include <Arduino.h>
#include <U8g2lib.h>
#include <bitset>
#include <STM32FreeRTOS.h>


//Constants
  const uint32_t interval = 100; //Display update interval
  volatile uint32_t currentStepSize = 0;
  volatile const char* currentNote = "";

  struct {
    std::bitset<32> inputs;
    SemaphoreHandle_t mutex;
    int32_t rotation = 0;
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
  static uint32_t phaseAcc = 0;
  phaseAcc += currentStepSize;

  int32_t Vout = (phaseAcc >> 24) - 128;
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

  vTaskStartScheduler();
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

void scanKeysTask(void * pvParameters) {
  const TickType_t xFrequency = 20/portTICK_PERIOD_MS;
  TickType_t xLastWakeTime = xTaskGetTickCount();

  uint8_t prevKnob3AB = 0b00;

  while(1){
    vTaskDelayUntil( &xLastWakeTime, xFrequency );
    uint32_t tempStepSize = 0;

    for(int i = 0; i < 4; i++){
      setRow(i);
      delayMicroseconds(3);
      std::bitset<4> cols = readCols();
      xSemaphoreTake(sysState.mutex, portMAX_DELAY);
      sysState.inputs[i*4] = cols[0];
      sysState.inputs[i*4+1] = cols[1];
      sysState.inputs[i*4+2] = cols[2];
      sysState.inputs[i*4+3] = cols[3];
      xSemaphoreGive(sysState.mutex);
    }

    // Decode knob 3: A = row3 col0 (bit 12), B = row3 col1 (bit 13)
    uint8_t currKnob3AB = (sysState.inputs[13] << 1) | sysState.inputs[12];
    int8_t rotation = 0;
    if      (prevKnob3AB == 0b00 && currKnob3AB == 0b01) rotation =  1;
    else if (prevKnob3AB == 0b11 && currKnob3AB == 0b10) rotation =  1;
    else if (prevKnob3AB == 0b10 && currKnob3AB == 0b11) rotation = -1;
    else if (prevKnob3AB == 0b01 && currKnob3AB == 0b00) rotation = -1;
    prevKnob3AB = currKnob3AB;

    xSemaphoreTake(sysState.mutex, portMAX_DELAY);
    sysState.rotation += rotation;
    xSemaphoreGive(sysState.mutex);

    xSemaphoreTake(sysState.mutex, portMAX_DELAY);
    for(int i = 0; i < 12; i++){
      if(sysState.inputs[i] == 0){
        tempStepSize = stepSizes[i];
        currentNote = noteNames[i];
        break;
      }
    }
    xSemaphoreGive(sysState.mutex);
    currentStepSize = tempStepSize;
  }
}

void loop() {
  // put your main code here, to run repeatedly:
  static uint32_t next = millis();
  static uint32_t count = 0;

  while (millis() < next);  //Wait for next interval

  next += interval;

  //Update display
  u8g2.clearBuffer();         // clear the internal memory
  u8g2.setFont(u8g2_font_ncenB08_tr); // choose a suitable font
  u8g2.drawStr(0,10,"Helllo World!");  // write something to the internal memory
  u8g2.setCursor(2,20);
  xSemaphoreTake(sysState.mutex, portMAX_DELAY);
  u8g2.print(sysState.inputs.to_ulong(),HEX);
  xSemaphoreGive(sysState.mutex);
  u8g2.drawStr(2, 30, (const char*)currentNote);
  u8g2.sendBuffer();          // transfer internal memory to the display

  //Toggle LED
  digitalToggle(LED_BUILTIN);
  
}