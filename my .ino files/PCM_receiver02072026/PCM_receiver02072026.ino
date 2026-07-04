#include <esp_now.h>
#include <WiFi.h>
#include <driver/i2s.h>
#include <math.h>
#include <esp_wifi.h>

//    LEFT USB, COM3

// I2S PCM5102A pins -> ESP32 GPIO
// BCK  -> ESP32 GPIO26
// LRCK -> ESP32 GPIO25
// DIN  -> ESP32 GPIO27

// PCM5102A control pins (SCK/FLT/DEMP/XSMT/FMT) are assumed hardwired
#define I2S_BCLK 26
#define I2S_LRC 25
#define I2S_DOUT 27
//#define outputPIN 19
//#define outputPIN 18 //extra output pins for later

#define USER_BTN 0  // Switch loudness

#define TABLE_SIZE 1024  // NEVER CHANGE FROM 2^N
// JUST DONT TOUCH TABLE_SIZE for LUT if its 256 or 128

float sineTable[TABLE_SIZE];

#define DEBUG_MODE 0

const float AMPLITUDES_OPTIONS[4] = {
  2400,   //safe and pleasant with Sender's ID choices
  12000,  //standard when no noise, also tested on Sender's ID choices
  16000,  //high end, likely loud
  32767,  //standard when noisy, dial down active speaker to comfort
};
volatile uint8_t AMP_IDX = 3;

struct SoundPayload {
  uint32_t freqS;
  uint32_t freqC;
  uint32_t numPeriods;
};

volatile bool playSound = false;
SoundPayload pendingPayload;
volatile uint32_t lastSoundTime = 0;

volatile bool buttonPressed = false;
volatile uint32_t lastUSERButton = 0;

volatile bool hasPrintedMAC = false;

const uint16_t SAMPLE_RATE = 96000;
const uint16_t HARD_LIMIT_SECONDS = 7;

void populateSineTable() {  //LUT, look up table, esp32 not melt this way :D
  for (int i = 0; i < TABLE_SIZE; i++) {
    sineTable[i] =
      sinf(2 * M_PI * i / TABLE_SIZE);
  }
};

void IRAM_ATTR onUSER() {
  uint32_t t = millis();
  if (t - lastUSERButton > 50) {
    buttonPressed = true;
    lastUSERButton = t;
  }
}

void onReceive(const esp_now_recv_info_t *info, const uint8_t *data, int len) {

  if (DEBUG_MODE) {
    Serial.printf("From: %02X:%02X:%02X:%02X:%02X:%02X\n",
                  info->src_addr[0], info->src_addr[1], info->src_addr[2],
                  info->src_addr[3], info->src_addr[4], info->src_addr[5]);
  }

  if (len == sizeof(SoundPayload)) {

    memcpy(&pendingPayload, data, sizeof(SoundPayload));
    playSound = true;
    if (DEBUG_MODE)
      Serial.print("\t VALID PACKAGE.\n");
  } else if (DEBUG_MODE) {
    Serial.printf("Unexpected message length: %d bytes\n", len);
  }
}

void setupI2S() {
  i2s_config_t cfg = {
    .mode = (i2s_mode_t)(I2S_MODE_MASTER | I2S_MODE_TX),
    .sample_rate = SAMPLE_RATE,
    .bits_per_sample = I2S_BITS_PER_SAMPLE_16BIT,
    .channel_format = I2S_CHANNEL_FMT_RIGHT_LEFT,
    .communication_format = I2S_COMM_FORMAT_STAND_I2S,
    .intr_alloc_flags = ESP_INTR_FLAG_LEVEL1,
    .dma_buf_count = 8,
    .dma_buf_len = 64,
    .use_apll = false,
    .tx_desc_auto_clear = true
  };

  i2s_pin_config_t pins = {
    .bck_io_num = I2S_BCLK,
    .ws_io_num = I2S_LRC,
    .data_out_num = I2S_DOUT,
    .data_in_num = I2S_PIN_NO_CHANGE
  };

  i2s_driver_install(I2S_NUM_0, &cfg, 0, NULL);
  i2s_set_pin(I2S_NUM_0, &pins);
}


void playTone(uint32_t sampleRate, uint32_t freq, uint32_t periods) {
  sampleRate = sampleRate > 96000 ? 96000 : sampleRate;
  i2s_set_sample_rates(I2S_NUM_0, sampleRate);
  float sample = 0;

  if (freq == 0 || freq > sampleRate / 2 || periods / freq >= HARD_LIMIT_SECONDS)
    return;

  uint64_t totalSamples = ((uint64_t)sampleRate * periods) / freq;

  uint32_t phase = 0;
  uint32_t phaseIncrement = ((uint64_t)freq * TABLE_SIZE << 16) / sampleRate;

  float AMPLITUDE = AMPLITUDES_OPTIONS[AMP_IDX];

  int16_t buf[128];
  int idx = 0;
  size_t written;

  for (uint32_t i = 0; i < totalSamples; i++) {

    uint32_t index = phase >> 16;
    phase += phaseIncrement;

    sample = AMPLITUDE * sineTable[index & (TABLE_SIZE - 1)];  //0111111111111111 ANDmask equivalent to modulo


    // fade in first 16+ samples and fade out last 16+ samples
    float veil = 1.0f;
    float fadeSamples = sampleRate / 200.0f;               //fade 0.5% of samples at start and 0.5% of samples at end
    fadeSamples = fadeSamples > 16 ? fadeSamples : 16.0f;  //fade in and out a minimium 16+16 = 32 samples, aka 1/4 of one i2s buffer

    if (i < fadeSamples) {
      veil = i / fadeSamples;
    } else if (i > totalSamples - fadeSamples - 1) {
      veil = (totalSamples - 1 - i) / fadeSamples;
    }

    sample *= veil;


    int16_t s = (int16_t)sample;

    // Both channels are written same sample(true mono)
    buf[idx++] = s;
    buf[idx++] = s;

    if (idx >= 128) {
      i2s_write(
        I2S_NUM_0,
        buf,
        sizeof(buf),
        &written,
        portMAX_DELAY);
      idx = 0;
    }
  }

  if (idx > 0) {
    while (idx < 128) {
      buf[idx++] = 0;
    }
    i2s_write(
      I2S_NUM_0,
      buf,
      idx * sizeof(int16_t),
      &written,
      portMAX_DELAY);
  }
}

//////////////////////////////////// MAIN MEAT BELOW

void setup() {
  Serial.begin(115200);

  //  PCM5102A controls pinout
  //   SCK  LOW  -> internal PLL / mode : "no external MCLK"
  //   FLT  LOW  -> normal filter latency
  //   DEMP LOW  -> de-emphasis off
  //   FMT  LOW  -> I2S format
  //   XSMT HIGH -> un-mute

  populateSineTable();

  setupI2S();

  WiFi.mode(WIFI_STA);
  WiFi.disconnect();
  esp_wifi_set_channel(1, WIFI_SECOND_CHAN_NONE);

  Serial.print("Receiver MAC: ");
  Serial.println(WiFi.macAddress());

  if (esp_now_init() != ESP_OK) {
    Serial.println("Error initializing ESP-NOW");
    return;
  }



  esp_now_register_recv_cb(onReceive);

  pinMode(USER_BTN, INPUT_PULLUP);
  attachInterrupt(digitalPinToInterrupt(USER_BTN), onUSER, FALLING);
}

void loop() {
  if (!hasPrintedMAC) {
    Serial.println("Receiver ready");
    Serial.println(WiFi.macAddress());
    hasPrintedMAC = true;
    Serial.printf("Base Loudness = %d [0,1,2,3] -> USER BUTTON CYCLE", AMP_IDX);
  }


  if (playSound) {
    Serial.printf(
      "Playing -> FreqS: %lu Hz | FreqC: %lu Hz | Periods: %lu\n",
      pendingPayload.freqS,
      pendingPayload.freqC,
      pendingPayload.numPeriods);


    SoundPayload p;

    noInterrupts();
    p = pendingPayload;
    playSound = false;
    interrupts();

    if (p.freqS <= 2 * p.freqC || p.freqC == 0 || p.freqS > 96000 || p.numPeriods == 0) {
      Serial.println("Error: Invalid payload");
      Serial.printf(
        "S:%lu C:%lu Periods:%lu\n",
        p.freqS,
        p.freqC,
        p.numPeriods);
    } else {
      playTone(p.freqS, p.freqC, p.numPeriods);
      lastSoundTime = millis();
    }
  }

  if (buttonPressed) {
    buttonPressed = false;

    if (DEBUG_MODE) {
      playTone(384000, 523, 350);
      delay(60);
      playTone(384000, 659, 450);
      delay(60);
      playTone(384000, 784, 550);
      lastSoundTime = millis();
    } else {
      AMP_IDX++;
      if (AMP_IDX >= 4)
        AMP_IDX = 0;
      Serial.printf("Amplitude index: %d\n", AMP_IDX);
    }
  }
}
