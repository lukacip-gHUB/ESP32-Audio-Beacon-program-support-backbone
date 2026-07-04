#include <esp_now.h>
#include <WiFi.h>
#include <esp_wifi.h>

//    RIGHT USB, COM5

#define TRIGGER_PIN 34  // Connected to PMOD / FPGA (disabled until later needs)
#define LOUD_PIN 36     // Unused until later needs
#define FREQ_PIN 39     // Unused until later needs

#define PMOD_ENABLED 0
#define DEBUG_MODE 0

uint8_t receiverAddress[] = { 0x8C, 0x4F, 0x00, 0x21, 0xBA, 0x80 };

//
struct SoundPayload {
  uint32_t freqS;       // Sampling frequency (Hz)
  uint32_t freqC;       // Wave / carrier frequency (Hz)
  uint32_t numPeriods;  // Number of periods to play
};

const SoundPayload PAYLOAD_MAP[9] = {
  { 96000, 12000, 8 },       // kvant
  { 96000, 8000, 800 },      // bip
  { 96000, 4000, 200 },      // chirp
  { 96000, 2000, 80 },       // blagajna
  { 24000, 1533, 3003 },     // nelagoda
  { 384000, 22000, 44000 },  // ultrazvuk1
  { 384000, 40000, 40000 },  // ultrazvuk2
  { 384000, 1000, 1000 },    // osciloskopski test PCM5102A
  { 96000, 1000, 1000 },     // osciloskopski test MAX98357A

};
uint8_t PAYLOAD_COUNT = (sizeof(PAYLOAD_MAP) / sizeof(PAYLOAD_MAP[0]));

// PMOD disabled
volatile uint32_t lastEdgeTime = 0;
volatile uint32_t calculatedPeriod = 0;
volatile uint32_t edgeCount = 0;
volatile bool signalActive = false;

volatile bool freshBoot = true;

const uint32_t EDGE_THRESHOLD = 8;

// PMOD disabled
void IRAM_ATTR onPmodChange() {
  uint32_t now = micros();
  if (lastEdgeTime == 0) {
    lastEdgeTime = now;
    return;
  }

  uint32_t delta = now - lastEdgeTime;
  if (delta > 20) {
    calculatedPeriod = delta * 2;
    lastEdgeTime = now;
    edgeCount++;
    signalActive = true;  // set but never read by main logic
  }
}

void sendPayload(uint32_t freqS, uint32_t freqC, uint32_t numPeriods) {
  SoundPayload payload = { freqS, freqC, numPeriods };

  Serial.printf("Sending → FreqS: %u Hz | FreqC: %u Hz | NumPeriods: %u\n", freqS, freqC, numPeriods);

  esp_err_t result = esp_now_send(receiverAddress, (uint8_t*)&payload, sizeof(payload));
  if (result != ESP_OK) {
    Serial.printf("Send error: %s\n", esp_err_to_name(result));
  }
}

#if ESP_ARDUINO_VERSION >= ESP_ARDUINO_VERSION_VAL(3, 0, 0)
// Arduino-ESP32 3.x or gerater
void onSent(const wifi_tx_info_t* info, esp_now_send_status_t status) {
  Serial.printf("Send to %02X:%02X:%02X:%02X:%02X:%02X — %s\n\n",
                info->des_addr[0], info->des_addr[1], info->des_addr[2],
                info->des_addr[3], info->des_addr[4], info->des_addr[5],
                status == ESP_NOW_SEND_SUCCESS ? "OK" : "FAILED");
}
#else
// Legacy Arduino-ESP32
void onSent(const uint8_t *mac_addr, esp_now_send_status_t status) {
  Serial.printf("Send to %02X:%02X:%02X:%02X:%02X:%02X — %s\n\n",
                mac_addr[0], mac_addr[1], mac_addr[2],
                mac_addr[3], mac_addr[4], mac_addr[5],
                status == ESP_NOW_SEND_SUCCESS ? "OK" : "FAILED");
}
#endif

void setup() {
  Serial.begin(115200);

  if (PMOD_ENABLED) {
    pinMode(TRIGGER_PIN, INPUT_PULLDOWN);
    attachInterrupt(digitalPinToInterrupt(TRIGGER_PIN), onPmodChange, CHANGE);
  }


  WiFi.mode(WIFI_STA);
  Serial.print("Sender MAC: ");
  Serial.println(WiFi.macAddress());

  if (esp_now_init() != ESP_OK) {
    Serial.println("Error initializing ESP-NOW");
    return;
  }

  esp_now_register_send_cb(onSent);

  esp_now_peer_info_t peerInfo = {};
  memcpy(peerInfo.peer_addr, receiverAddress, 6);
  peerInfo.channel = 1;
  peerInfo.encrypt = false;

  if (esp_now_add_peer(&peerInfo) != ESP_OK) {
    Serial.println("Failed to add peer");
    return;
  }
}

void loop() {
  if (freshBoot) {
    Serial.println("ESP-NOW sender ready.");
    Serial.println("Format1: <FreqS>,<FreqC>,<NumPeriods>");
    Serial.println("e.g.: 96000,12000,8\n\n");
    Serial.println("Format2: ID <ID>");
    Serial.println("e.g.: ID 2\n");
    freshBoot = false;
  }


  if (Serial.available()) {
    String input = Serial.readStringUntil('\n');
    input.trim();

    // Input type 1: "ID %u"
    if (input.startsWith("ID ")) {

      uint32_t id = (uint32_t)input.substring(3).toInt();

      if (id >= PAYLOAD_COUNT) {
        Serial.printf("Invalid ID. Use: ID <0 - %u>\n", PAYLOAD_COUNT - 1);
      } else {
        Serial.printf("\tSending ID: %u\n", id);

        sendPayload(PAYLOAD_MAP[id].freqS, PAYLOAD_MAP[id].freqC, PAYLOAD_MAP[id].numPeriods);
      }
    }

    // Input type 2: "%u,%u,%u"
    else {

      uint32_t freqS, freqC, numPeriods;

      int parsed = sscanf(
        input.c_str(),
        "%u,%u,%u",
        &freqS,
        &freqC,
        &numPeriods);

      if (parsed == 3) {
        if (freqS == 0 || freqC == 0 || numPeriods == 0) {
          Serial.println("Error: all three values must be non-zero.");
        } else {
          if (freqS > 96000) {
            Serial.println("####Warning: sampling frequency may not exceed 96kHz when using MAX98357A-class direct amplifiers.");
          }
          if (DEBUG_MODE && numPeriods*1000 / freqC <= 300) {
            Serial.printf("\n####Warning: time of your sound = numPeriods/freqC [%f ms]", numPeriods * 1000.0 / freqC);
          }
          if (freqS < 2 * freqC) {
            Serial.println("Error: sampling frequency must be at least twice the actual frequency.");
          } else {
            sendPayload(freqS, freqC, numPeriods);
          }
        }

      }

      else {
        Serial.println("Bad format.");
        Serial.println("Use either:");
        Serial.println("  ID <number>");
        Serial.println("or");
        Serial.println("  <freqS>,<freqC>,<numPeriods>");
        Serial.println("Examples:");
        Serial.println("  ID 2");
        Serial.println("  96000,12000,80");
      }
    }
  }

  delay(1);
}