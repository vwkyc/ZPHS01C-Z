#include <Zigbee.h>

#define RX_PIN 4
#define TX_PIN 5

ZigbeeTempSensor tempSensor(10);
ZigbeeCarbonDioxideSensor co2Sensor(11);
ZigbeePM25Sensor pm25Sensor(12);
ZigbeePressureSensor vocSensor(13); // VOC exposed via pressure cluster

volatile int32_t identifyCmd = -1;

static void setLed(bool on) {
  rgbLedWriteOrdered(RGB_BUILTIN, LED_COLOR_ORDER_RGB, 0, on ? RGB_BRIGHTNESS : 0, 0);
}

void onIdentifyCommand(uint16_t time) {
  Serial.printf("Identify command received. Blinking for %u seconds\n", time);
  identifyCmd = time;
}

void setup() {
  Serial.begin(115200);
  Serial1.begin(9600, SERIAL_8N1, RX_PIN, TX_PIN);
  pinMode(BOOT_PIN, INPUT_PULLUP);
  setLed(false);

  if (!Zigbee.role(ZIGBEE_END_DEVICE)) {
    Serial.println("Zigbee failed to init!");
    delay(1000);
    ESP.restart();
  }

  tempSensor.addHumiditySensor();
  tempSensor.setMinMaxValue(-10.0f, 80.0f);

  ZigbeeEP *endpoints[] = {&tempSensor, &co2Sensor, &pm25Sensor, &vocSensor};
  for (ZigbeeEP *ep : endpoints) {
    ep->setManufacturerAndModel("Winsen", "ZPHS01C Air Monitor");
    ep->onIdentify(onIdentifyCommand);
    Zigbee.addEndpoint(ep);
  }

  if (!Zigbee.begin()) {
    Serial.println("Zigbee failed to start!");
    delay(1000);
    ESP.restart();
  }

  tempSensor.setReporting(5, 60, 0.1f);
  tempSensor.setHumidityReporting(5, 60, 1.0f);
  co2Sensor.setReporting(5, 60, 10);
  pm25Sensor.setReporting(5, 60, 1.0f);
  vocSensor.setReporting(5, 60, 1);
  Serial.println("Zigbee Air Quality Monitor started");
}

void loop() {
  uint32_t now = millis();

  // Factory reset to pairing mode if BOOT is held for 5s
  static uint32_t pressStart = 0;
  if (digitalRead(BOOT_PIN) == LOW) {
    if (!pressStart) {
      pressStart = now | 1;
    } else if (now - pressStart >= 5000) {
      Serial.println("Factory resetting Zigbee to enter pairing mode...");
      Zigbee.factoryReset();
      for (;;) delay(100);
    }
  } else {
    pressStart = 0;
  }

  // Request active-upload stream every 5s if sensor goes silent
  static uint32_t lastPoll = 0;
  static uint32_t lastData = 0;
  if (now - lastData > 5000 && now - lastPoll > 5000) {
    static constexpr uint8_t pollCmd[] = {0x11, 0x02, 0x01, 0x00, 0xEC};
    lastPoll = now;
    Serial1.write(pollCmd, sizeof(pollCmd));
  }

  // Read and parse ZPHS01C frames (0x01 = 14B active, 0x02 = 18B Q&A)
  static uint8_t rxBuf[32];
  static uint8_t rxLen = 0;
  while (Serial1.available() > 0) {
    if (rxLen == sizeof(rxBuf)) {
      memmove(rxBuf, rxBuf + 1, sizeof(rxBuf) - 1);
      rxLen--;
    }
    rxBuf[rxLen++] = (uint8_t)Serial1.read();
  }

  uint8_t pos = 0;
  while (rxLen - pos >= 4) {
    if (rxBuf[pos] != 0x16) {
      pos++;
      continue;
    }
    uint16_t expectedLen = rxBuf[pos + 1] + 3;
    if (expectedLen < 4 || expectedLen > sizeof(rxBuf)) {
      pos++;
      continue;
    }
    if (rxLen - pos < expectedLen) break;

    uint8_t sum = 0;
    for (uint8_t i = 0; i < expectedLen - 1; i++) sum += rxBuf[pos + i];
    uint8_t cs = (uint8_t)(-sum);

    if (cs == rxBuf[pos + expectedLen - 1]) {
      lastData = now;
      uint8_t cmd = rxBuf[pos + 2];
      if ((cmd == 0x01 && expectedLen == 14) || (cmd == 0x02 && expectedLen == 18)) {
        const uint8_t *d = &rxBuf[pos + 3];
        uint16_t co2 = (d[0] << 8) | d[1];
        uint16_t voc = (d[2] << 8) | d[3];
        float hum = ((d[4] << 8) | d[5]) / 10.0f;
        float temp = ((int)((d[6] << 8) | d[7]) - 500) / 10.0f;
        uint16_t pm25 = (d[8] << 8) | d[9];

        Serial.printf("CO2: %u ppm, VOC/CH2O: %u, Hum: %.1f %%, Temp: %.1f C, PM2.5: %u ug/m3\n",
                      co2, voc, hum, temp, pm25);
        tempSensor.setTemperature(temp);
        tempSensor.setHumidity(hum);
        co2Sensor.setCarbonDioxide((float)co2);
        pm25Sensor.setPM25((float)pm25);
        vocSensor.setPressure((int16_t)voc);
      }
      pos += expectedLen;
    } else {
      Serial.printf("Checksum failed! Expected %02X, got %02X\n", cs, rxBuf[pos + expectedLen - 1]);
      pos++;
    }
  }
  if (pos > 0) {
    rxLen -= pos;
    if (rxLen > 0) memmove(rxBuf, rxBuf + pos, rxLen);
  }

  // Handle Identify LED blink (toggle only on state change; clean off on stop/expiry)
  static bool ledOn = false;
  static uint32_t identifyStart = 0;
  static uint32_t identifyDuration = 0;
  int32_t cmd = identifyCmd;
  if (cmd >= 0) {
    identifyCmd = -1;
    identifyStart = now;
    identifyDuration = (uint32_t)cmd * 1000UL;
  }
  bool wantLed = false;
  if (identifyDuration > 0) {
    if (now - identifyStart >= identifyDuration) {
      identifyDuration = 0;
    } else {
      wantLed = ((now - identifyStart) / 500) % 2 == 0;
    }
  }
  if (wantLed != ledOn) {
    ledOn = wantLed;
    setLed(ledOn);
  }

  delay(10);
}
