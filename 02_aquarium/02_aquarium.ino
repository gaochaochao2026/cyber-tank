// ===========================================================================
//  Cyber Tank v1 — 鱼缸画面
//  ESP32-S3-N16R8 + 1.28" 240x240 GC9A01 圆屏
//
//  鱼缸渲染部分来自 army321/esp32-aquarium-lite（MIT）：
//  https://github.com/army321/esp32-aquarium-lite
//  显示改为 LovyanGFX 全屏 RGB565 推送。
// ===========================================================================

#include <Arduino.h>
#include <esp_system.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <time.h>
#include <sys/time.h>
#include <string.h>
#include <esp_idf_version.h>
#include "sntp.h"
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <LovyanGFX.hpp>
#include "Render.h"

#if __has_include("secrets.h")
#include "secrets.h"
#endif
#ifndef WIFI_SSID
#define WIFI_SSID "Xiaomi 15"
#endif
#ifndef WIFI_PASSWORD
#define WIFI_PASSWORD "@8691687"
#endif

// 屏幕接线（与 01_screen_test 相同）
#define TFT_SCLK      12
#define TFT_MOSI      11
#define TFT_CS         4
#define TFT_DC        16
#define TFT_RST       15
#define TFT_SPI_HZ     40000000
#define TFT_INVERT     true
#define TFT_RGB_ORDER  false
#define TFT_ROTATION   0
#define TFT_OFFSET_Y   0

// 板载 RGB 状态灯（WS2812，GPIO48）：红=未联网，蓝=联网中，绿=联网成功
#define RGB_LED_PIN 48
static const uint8_t RGB_LED_LEVEL = 40;  // 亮度 0~255，取低值省电
static uint8_t rgbLedState = 0xFF;        // 0=红 1=蓝 2=绿，0xFF=尚未点亮
enum { LED_OFFLINE = 0, LED_CONNECTING = 1, LED_ONLINE = 2 };

static void rgbLedSet(uint8_t state) {
  if (state == rgbLedState) return;
  rgbLedState = state;
  static const uint8_t kColors[3][3] = {
      {255, 0, 0}, {0, 0, 255}, {0, 255, 0},
  };
  const uint8_t* c = kColors[state];
  neopixelWrite(RGB_LED_PIN,
                (uint8_t)((uint32_t)c[0] * RGB_LED_LEVEL / 255),
                (uint8_t)((uint32_t)c[1] * RGB_LED_LEVEL / 255),
                (uint8_t)((uint32_t)c[2] * RGB_LED_LEVEL / 255));
}

class LGFX : public lgfx::LGFX_Device {
  lgfx::Panel_GC9A01 _panel;
  lgfx::Bus_SPI _bus;

 public:
  LGFX() {
    {
      auto cfg = _bus.config();
      cfg.spi_host    = SPI2_HOST;
      cfg.spi_mode    = 0;
      cfg.freq_write  = TFT_SPI_HZ;
      cfg.freq_read   = 16000000;
      cfg.spi_3wire   = false;
      cfg.use_lock    = true;
      cfg.dma_channel = SPI_DMA_CH_AUTO;
      cfg.pin_sclk    = TFT_SCLK;
      cfg.pin_mosi    = TFT_MOSI;
      cfg.pin_miso    = -1;
      cfg.pin_dc      = TFT_DC;
      _bus.config(cfg);
      _panel.setBus(&_bus);
    }
    {
      auto cfg = _panel.config();
      cfg.pin_cs          = TFT_CS;
      cfg.pin_rst         = TFT_RST;
      cfg.pin_busy        = -1;
      cfg.panel_width     = 240;
      cfg.panel_height    = 240;
      cfg.offset_x        = 0;
      cfg.offset_y        = TFT_OFFSET_Y;
      cfg.offset_rotation = 0;
      cfg.readable        = false;
      cfg.invert          = TFT_INVERT;
      cfg.rgb_order       = TFT_RGB_ORDER;
      cfg.dlen_16bit      = false;
      cfg.bus_shared      = false;
      _panel.config(cfg);
    }
    setPanel(&_panel);
  }
};

static LGFX tft;
static uint16_t frame[240 * 240];
static LGFX_Sprite overlaySprite(&tft);

static uint32_t lastFrame = 0;
static uint32_t lastReport = 0;
static uint32_t frameCount = 0;
static float cyclePos = 0.0f;
static uint32_t accRenderUs = 0, accConvertUs = 0, accPushUs = 0;
static const uint8_t BOOT_BUTTON_PIN = 0;
static const uint32_t BUTTON_DEBOUNCE_MS = 35;
static int backgroundMode = 2;
static uint8_t backgroundIndex = 0;
static bool buttonRawState = HIGH;
static bool buttonStableState = HIGH;
static uint32_t buttonChangedAt = 0;

static float weatherLat = 0.0f, weatherLon = 0.0f, weatherTemp = 0.0f;
static int weatherCode = 0;
static bool weatherLocationValid = false, weatherValid = false;
static bool weatherRequestFailed = false;
static const uint32_t NETWORK_INTERVAL_MS = 30UL * 60UL * 1000UL;
static volatile bool ntpSyncReceived = false;

struct WeatherDisplayState {
  bool valid;
  bool failed;
  float temperature;
  int code;
};

static WeatherDisplayState weatherDisplay = {};
static portMUX_TYPE weatherMux = portMUX_INITIALIZER_UNLOCKED;

static void publishWeatherDisplay() {
  portENTER_CRITICAL(&weatherMux);
  weatherDisplay.valid = weatherValid;
  weatherDisplay.failed = weatherRequestFailed;
  weatherDisplay.temperature = weatherTemp;
  weatherDisplay.code = weatherCode;
  portEXIT_CRITICAL(&weatherMux);
}

static bool reportWeatherFailure() {
  weatherRequestFailed = true;
  publishWeatherDisplay();
  return false;
}

static void onNtpTimeSync(struct timeval*) {
  ntpSyncReceived = true;
}

static bool connectWiFi() {
  rgbLedSet(LED_CONNECTING);
  if (strlen(WIFI_SSID) == 0) {
    Serial.println("WiFi not configured; add credentials to secrets.h");
    rgbLedSet(LED_OFFLINE);
    return false;
  }

  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  WiFi.setAutoReconnect(false);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  Serial.println("Starting scheduled WiFi refresh");

  uint32_t started = millis();
  while (WiFi.status() != WL_CONNECTED &&
         millis() - started < 20000UL) {
    vTaskDelay(pdMS_TO_TICKS(250));
  }
  if (WiFi.status() != WL_CONNECTED) {
    Serial.printf("WiFi connection failed, status=%d\n", (int)WiFi.status());
    rgbLedSet(LED_OFFLINE);
    return false;
  }

  Serial.println("WiFi connected");
  rgbLedSet(LED_ONLINE);
  return true;
}

static void stopNetwork() {
#if ESP_IDF_VERSION_MAJOR >= 5
  if (esp_sntp_enabled()) esp_sntp_stop();
#else
  if (sntp_enabled()) sntp_stop();
#endif
  WiFi.disconnect(true, false);
  WiFi.mode(WIFI_OFF);
  rgbLedSet(LED_OFFLINE);
  Serial.println("WiFi off until next 30-minute refresh");
}

static bool locateWeather() {
  WiFiClientSecure client;
  client.setInsecure();
  HTTPClient http;
  http.setTimeout(15000);
  if (!http.begin(client, "https://ipwho.is/?fields=success,latitude,longitude")) {
    Serial.println("Location: request initialization failed");
    return reportWeatherFailure();
  }

  int status = http.GET();
  if (status != HTTP_CODE_OK) {
    Serial.printf("Location: HTTP %d\n", status);
    http.end();
    return reportWeatherFailure();
  }

  String payload = http.getString();
  http.end();
  DynamicJsonDocument doc(4096);
  DeserializationError error = deserializeJson(doc, payload);
  if (error) {
    Serial.printf("Location: JSON %s\n", error.c_str());
    return reportWeatherFailure();
  }
  if (!(doc["success"] | false)) {
    Serial.println("Location: service returned failure");
    return reportWeatherFailure();
  }

  float lat = doc["latitude"] | 0.0f;
  float lon = doc["longitude"] | 0.0f;
  if (lat < -90.0f || lat > 90.0f || lon < -180.0f || lon > 180.0f ||
      (lat == 0.0f && lon == 0.0f)) {
    Serial.println("Location: invalid coordinates");
    return reportWeatherFailure();
  }

  weatherLat = lat;
  weatherLon = lon;
  weatherLocationValid = true;
  Serial.printf("Weather location from public IP: %.2f, %.2f\n", lat, lon);
  return true;
}

static bool fetchWeather() {
  WiFiClientSecure client;
  client.setInsecure();
  HTTPClient http;
  http.setTimeout(15000);

  char url[256];
  snprintf(url, sizeof(url),
           "https://api.open-meteo.com/v1/forecast?"
           "latitude=%.2f&longitude=%.2f"
           "&current=temperature_2m,weather_code"
           "&timezone=Asia%%2FShanghai",
           weatherLat, weatherLon);
  if (!http.begin(client, url)) {
    Serial.println("Weather: request initialization failed");
    return reportWeatherFailure();
  }

  int status = http.GET();
  if (status != HTTP_CODE_OK) {
    Serial.printf("Weather: HTTP %d\n", status);
    http.end();
    return reportWeatherFailure();
  }

  String payload = http.getString();
  http.end();
  DynamicJsonDocument doc(2048);
  DeserializationError error = deserializeJson(doc, payload);
  if (error) {
    Serial.printf("Weather: JSON %s\n", error.c_str());
    return reportWeatherFailure();
  }
  JsonObject current = doc["current"];
  if (current.isNull() ||
      !current["temperature_2m"].is<float>() ||
      !current["weather_code"].is<int>()) {
    Serial.println("Weather: response is missing current conditions");
    return reportWeatherFailure();
  }

  weatherTemp = current["temperature_2m"].as<float>();
  weatherCode = current["weather_code"].as<int>();
  weatherValid = true;
  weatherRequestFailed = false;
  publishWeatherDisplay();
  Serial.printf("Weather updated: %.1f C, code=%d\n", weatherTemp, weatherCode);
  return true;
}

static void weatherTask(void*) {
  for (;;) {
    uint32_t cycleStarted = millis();
    if (connectWiFi()) {
      ntpSyncReceived = false;
      sntp_set_time_sync_notification_cb(onNtpTimeSync);
      configTzTime("CST-8", "ntp.aliyun.com", "ntp.tencent.com", "pool.ntp.org");

      uint32_t syncStarted = millis();
      while (!ntpSyncReceived && millis() - syncStarted < 15000UL) {
        vTaskDelay(pdMS_TO_TICKS(100));
      }
      Serial.println(ntpSyncReceived ? "NTP time synchronized" : "NTP sync timed out");

      if (!weatherLocationValid) {
        locateWeather();
      }
      if (weatherLocationValid) {
        fetchWeather();
      }
    } else {
      reportWeatherFailure();
    }

    stopNetwork();

    uint32_t elapsed = millis() - cycleStarted;
    if (elapsed < NETWORK_INTERVAL_MS) {
      vTaskDelay(pdMS_TO_TICKS(NETWORK_INTERVAL_MS - elapsed));
    }
  }
}

static const char* weatherLabel(int code) {
  if (code == 0) return "晴";
  if (code == 1) return "晴间多云";
  if (code == 2) return "多云";
  if (code == 3) return "阴";
  if (code == 45 || code == 48) return "雾";
  if (code == 51 || code == 53 || code == 61) return "小雨";
  if (code == 55 || code == 63) return "中雨";
  if (code == 65) return "大雨";
  if (code == 56 || code == 57 || code == 66 || code == 67) return "冻雨";
  if (code == 71 || code == 85) return "小雪";
  if (code == 73) return "中雪";
  if (code == 75 || code == 86) return "大雪";
  if (code == 77) return "雪粒";
  if (code == 80) return "小阵雨";
  if (code == 81) return "中阵雨";
  if (code == 82) return "大阵雨";
  if (code == 95) return "雷阵雨";
  if (code == 96 || code == 99) return "雷暴冰雹";
  return "未知";
}

static void drawOverlay() {
  overlaySprite.setTextSize(1);

  time_t now = time(nullptr);
  struct tm localTime;
  if (now > 1700000000 && localtime_r(&now, &localTime)) {
    static const char* weekdays[] = {"日", "一", "二", "三", "四", "五", "六"};
    char dateText[24], timeText[12];
    snprintf(dateText, sizeof(dateText), "%02d/%02d %s",
             localTime.tm_mon + 1, localTime.tm_mday, weekdays[localTime.tm_wday]);
    snprintf(timeText, sizeof(timeText), "%02d:%02d:%02d",
             localTime.tm_hour, localTime.tm_min, localTime.tm_sec);
    overlaySprite.setFont(&fonts::efontCN_16);
    overlaySprite.setTextColor(0xBFFF);
    overlaySprite.drawCentreString(dateText, 120, 10, &fonts::efontCN_16);
    overlaySprite.setFont(&fonts::Font4);
    overlaySprite.setTextColor(0xFFFF);
    overlaySprite.drawCentreString(timeText, 120, 29, &fonts::Font4);
  } else {
    overlaySprite.setFont(&fonts::efontCN_16);
    overlaySprite.setTextColor(0xBFFF);
    overlaySprite.drawCentreString("时间同步中", 120, 20, &fonts::efontCN_16);
  }

  WeatherDisplayState display;
  portENTER_CRITICAL(&weatherMux);
  display = weatherDisplay;
  portEXIT_CRITICAL(&weatherMux);

  char weatherText[64];
  if (display.valid) {
    snprintf(weatherText, sizeof(weatherText), "%.0f℃ %s",
             display.temperature, weatherLabel(display.code));
  } else if (display.failed) {
    snprintf(weatherText, sizeof(weatherText), "天气获取失败");
  } else if (WiFi.status() != WL_CONNECTED) {
    snprintf(weatherText, sizeof(weatherText), "等待网络");
  } else {
    snprintf(weatherText, sizeof(weatherText), "天气获取中");
  }
  overlaySprite.setFont(&fonts::efontCN_16);
  overlaySprite.setTextColor(0xFFFF);
  overlaySprite.drawCentreString(weatherText, 120, 203, &fonts::efontCN_16);
}

static void handleBackgroundButton(uint32_t now) {
  bool reading = digitalRead(BOOT_BUTTON_PIN);
  if (reading != buttonRawState) {
    buttonRawState = reading;
    buttonChangedAt = now;
  }

  if (now - buttonChangedAt >= BUTTON_DEBOUNCE_MS &&
      reading != buttonStableState) {
    buttonStableState = reading;
    if (buttonStableState == LOW) {
      static const uint8_t modes[] = {2, 0, 1, 3};
      static const char* names[] = {"Fish tank", "Jellyfish", "Manta ray", "Guppy"};
      backgroundIndex = (backgroundIndex + 1) % 4;
      backgroundMode = modes[backgroundIndex];
      Serial.printf("Background: %s\n", names[backgroundIndex]);
    }
  }
}

void setup() {
  Serial.begin(115200);
  delay(300);

  rgbLedSet(LED_OFFLINE);
  pinMode(BOOT_BUTTON_PIN, INPUT_PULLUP);
  buttonRawState = buttonStableState = digitalRead(BOOT_BUTTON_PIN);
  tft.init();
  tft.setRotation(TFT_ROTATION);
  tft.setSwapBytes(true);
  tft.fillScreen(TFT_BLACK);
  overlaySprite.setColorDepth(16);
  overlaySprite.setBuffer(frame, 240, 240, 16);

  tide::startTank(esp_random() & 65535);
  tide::startReef(esp_random() & 65535);
  if (xTaskCreatePinnedToCore(weatherTask, "weather", 8192, nullptr, 1, nullptr, 0) != pdPASS) {
    Serial.println("Weather task creation failed");
    weatherRequestFailed = true;
    publishWeatherDisplay();
  }
  lastFrame = millis();
  lastReport = millis();

  Serial.println("Cyber Tank aquarium started");
}

void loop() {
  uint32_t now = millis();
  handleBackgroundButton(now);
  uint32_t dt = now - lastFrame;
  if (dt < 33) {
    delay(1);
    return;
  }
  lastFrame = now;

  uint32_t step = (dt > 100) ? 100 : dt;
  if (backgroundMode == 3) tide::stepReef(step * 0.001f);
  else tide::stepTank(step * 0.001f);

  cyclePos += step / 24000.0f;
  if (cyclePos >= 1.0f) cyclePos -= 1.0f;

  uint32_t t0 = micros();
  tide::render(backgroundMode, cyclePos);
  uint32_t t1 = micros();
  for (int i = 0; i < 240 * 240; ++i) {
    frame[i] = tide::colors[tide::light[i]];
  }
  uint32_t t2 = micros();
  drawOverlay();
  tft.pushImage(0, 0, 240, 240, frame);
  uint32_t t3 = micros();
  accRenderUs += t1 - t0;
  accConvertUs += t2 - t1;
  accPushUs += t3 - t2;

  ++frameCount;
  if (now - lastReport >= 5000) {
    Serial.printf("fps=%.1f render=%.1fms convert=%.1fms push=%.1fms heap=%u\n",
                  frameCount * 1000.0f / (now - lastReport),
                  accRenderUs / 1000.0f / frameCount,
                  accConvertUs / 1000.0f / frameCount,
                  accPushUs / 1000.0f / frameCount,
                  (unsigned)ESP.getFreeHeap());
    frameCount = 0;
    lastReport = now;
    accRenderUs = accConvertUs = accPushUs = 0;
  }
}
