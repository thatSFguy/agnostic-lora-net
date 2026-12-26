// The T-Deck messenger with a made-up network: to judge the screens on the real thing.

#include <Arduino.h>
#include "DemoMessenger.h"
#include "../ui/DeckUi.h"
#include "../device/DeckDevice.h"
#include "../device/DeckInput.h"
#include "../device/DeckTouch.h"

#define PIN_POWER    10      // radio, screen, keyboard, speaker
#define PIN_SCK      40
#define PIN_MISO     38
#define PIN_MOSI     41
#define PIN_SDA      18
#define PIN_SCL      8

volatile int16_t DeckInput::_edges[4] = { 0, 0, 0, 0 };
void IRAM_ATTR DeckInput::isrUp()    { _edges[0]++; }
void IRAM_ATTR DeckInput::isrDown()  { _edges[1]++; }
void IRAM_ATTR DeckInput::isrLeft()  { _edges[2]++; }
void IRAM_ATTR DeckInput::isrRight() { _edges[3]++; }

static DeckDevice    device(SPI, "demo");
static DemoMessenger net;
static DeckUi        ui(device, net);
static DeckInput     input;
static DeckTouch     touch;

void setup() {
  Serial.begin(115200);
  pinMode(PIN_POWER, OUTPUT);
  digitalWrite(PIN_POWER, HIGH);
  for (int cs : { 9, 12, 39 }) { pinMode(cs, OUTPUT); digitalWrite(cs, HIGH); }   // radio, screen, SD card
  delay(50);
  SPI.begin(PIN_SCK, PIN_MISO, PIN_MOSI);
  Wire.begin(PIN_SDA, PIN_SCL);
  if (!device.begin()) while (true) { Serial.println("no memory for the screen: PSRAM not found"); delay(2000); }
  input.begin(Wire);
  touch.begin(Wire);
  ui.begin();
}

void loop() {
  const int key = input.read();
  if (key > 0) ui.key(key);
  switch (touch.read()) {
    case TOUCH_TAP:  ui.tap(touch.x, touch.y); break;
    case TOUCH_DRAG: ui.drag(touch.dy); break;
    default: break;
  }
  device.keyboard = input.keyboardPresent();
  ui.loop();
  device.loop();

  static uint32_t next = 0;
  if ((int32_t)(millis() - next) >= 0) {
    next = millis() + 10000;
    Serial.printf("[deck] up=%lus heap=%u psram=%u keyboard=%d touch=%d batt=%umV\n", millis() / 1000,
                  (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getFreePsram(), device.keyboard, touch.present(), device.batteryMv());
  }
  delay(2);
}
