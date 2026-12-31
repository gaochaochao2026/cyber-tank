// ===========================================================================
//  Cyber Tank v3 — 鱼缸 + 手机控制 + 时间天气
//  ESP32-S3-N16R8 + 1.28" 240x240 GC9A01 圆屏
//
//  鱼缸 AI 来自 army321/esp32-aquarium-lite（MIT）；当前画面为 3 条原创卡通
//  小丑鱼、2 只海月水母、水草与珊瑚，黑底保持不变，气泡为独立粒子。
//  鱼会躲进水草，只有鱼抢食；所有素材均为原创矢量绘制，不使用照片。
//  显示：LovyanGFX；网络：WiFi + WebServer + NTP + Open-Meteo。
// ===========================================================================

#include <Arduino.h>
#include <esp_system.h>
#include <esp_heap_caps.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include <ArduinoJson.h>
#include <Preferences.h>
#include <FFat.h>
#include <AnimatedGIF.h>
#include <DNSServer.h>
#include <time.h>
#include <math.h>
#include <LovyanGFX.hpp>
#include "Render.h"
#include "FishSmooth.h"
#include "wifi_page.h"
#if __has_include("secrets.h")
#include "secrets.h"
#endif
#ifndef WIFI_SSID
#define WIFI_SSID ""
#endif
#ifndef WIFI_PASSWORD
#define WIFI_PASSWORD ""
#endif

// ----------------------------- 显示接线 -----------------------------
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

// 板载 RGB 状态灯（WS2812，GPIO48）：红=未联网，蓝=联网中，联机成功后熄灭省电
#define RGB_LED_PIN 48
static const uint8_t RGB_LED_LEVEL = 40;  // 亮度 0~255，取低值省电
static uint8_t rgbLedState = 0xFF;        // 0=红 1=蓝 2=灭(联机成功)，0xFF=尚未点亮
enum { LED_OFFLINE = 0, LED_CONNECTING = 1, LED_ONLINE = 2 };

static void rgbLedSet(uint8_t state) {
  if (state == rgbLedState) return;
  rgbLedState = state;
  // 联机成功（LED_ONLINE）不再绿色常亮，直接熄灭：断网时红灯会再次亮起提示
  static const uint8_t kColors[3][3] = {
      {255, 0, 0}, {0, 0, 255}, {0, 0, 0},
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
static uint16_t* frame = nullptr;
static LGFX_Sprite screenSprite(&tft);

static uint32_t lastFrame = 0;
static uint32_t lastReport = 0;
static uint32_t frameCount = 0;
static float cyclePos = 0.0f;
static uint32_t bootMs = 0;

enum { MODE_FISH = 0, MODE_CLOCK = 1, MODE_FIREWORKS = 2, MODE_GIF = 3, MODE_IMAGE = 4, MODE_CUSTOM = 5,
       MODE_SHARK = 6, MODE_JELLY = 7, MODE_MANTA = 8, MODE_TURTLE = 9 };
static int currentMode = MODE_FISH;
static uint8_t displayRotation = TFT_ROTATION;
static bool displayMirror = false;

// BOOT 按键（GPIO0）：短按下一个模式，鱼缸模式下双击投喂
static const uint8_t BOOT_BUTTON_PIN = 0;
static const uint32_t BOOT_DEBOUNCE_MS = 25;
static const uint32_t BOOT_DOUBLE_CLICK_MS = 500;
static volatile bool bootNextModeRequested = false;
static volatile bool bootFeedRequested = false;
static uint32_t lastClockDraw = 0;
static uint32_t lastFireworksDraw = 0;
static bool timeConfigured = false;

struct ProvinceMap {
  const char* zh;
  const char* en;
};
static const ProvinceMap PROVINCES[] = {
  {"北京", "BEIJING"}, {"天津", "TIANJIN"}, {"上海", "SHANGHAI"}, {"重庆", "CHONGQING"},
  {"河北", "HEBEI"}, {"山西", "SHANXI"}, {"辽宁", "LIAONING"}, {"吉林", "JILIN"},
  {"黑龙江", "HEILONGJIANG"}, {"江苏", "JIANGSU"}, {"浙江", "ZHEJIANG"}, {"安徽", "ANHUI"},
  {"福建", "FUJIAN"}, {"江西", "JIANGXI"}, {"山东", "SHANDONG"}, {"河南", "HENAN"},
  {"湖北", "HUBEI"}, {"湖南", "HUNAN"}, {"广东", "GUANGDONG"}, {"海南", "HAINAN"},
  {"四川", "SICHUAN"}, {"贵州", "GUIZHOU"}, {"云南", "YUNNAN"}, {"陕西", "SHAANXI"},
  {"甘肃", "GANSU"}, {"青海", "QINGHAI"}, {"台湾", "TAIWAN"}, {"内蒙古", "INNER MONGOLIA"},
  {"广西", "GUANGXI"}, {"西藏", "TIBET"}, {"宁夏", "NINGXIA"}, {"新疆", "XINJIANG"},
  {"香港", "HONG KONG"}, {"澳门", "MACAU"}
};
static const int PROVINCE_COUNT = sizeof(PROVINCES) / sizeof(PROVINCES[0]);

static Preferences prefs;
static float weatherLat = 0.0f;
static float weatherLon = 0.0f;
static String locationName = "未设置";
static String locationLabel = "AUTO";
static bool weatherLocationValid = false;

// 地址列表：最多 8 个，手机网页逐个搜索添加；时钟模式下 BOOT 双击切换，
// 或开启自动轮播（LOCATION_AUTO_ROTATE_MS）。
static const int LOCATION_MAX = 8;
struct SavedLocation {
  char name[48];
  float lat;
  float lon;
};
static SavedLocation savedLocations[LOCATION_MAX];
static int savedLocationCount = 0;
static int savedLocationIndex = 0;      // 当前使用的地址
static bool locationAutoRotate = false;
static uint32_t locationRotateAt = 0;
static const uint32_t LOCATION_AUTO_ROTATE_MS = 30UL * 1000UL;

static bool weatherValid = false;
static float weatherTemp = 0.0f;
static float weatherTmax = 0.0f;
static float weatherTmin = 0.0f;
static int weatherHumidity = 0;
static int weatherCode = 0;
static uint32_t lastWeatherAttempt = 0;
static uint32_t lastWeatherOk = 0;

struct RainDrop {
  int16_t x;
  int16_t y;
  int16_t len;
  int16_t speed;
};
static RainDrop rainDrops[80];
static bool rainDropsReady = false;

// 烟花粒子
struct Spark {
  float x, y, vx, vy;
  uint16_t color;
  uint8_t life;
  uint8_t maxLife;
  uint8_t size;
};
struct Rocket {
  float x, y, vy, targetY;
  float power;
  uint16_t color;
  bool active;
};
static const int MAX_SPARKS = 360;
static const int MAX_ROCKETS = 4;
static Spark sparks[MAX_SPARKS];
static int sparkCount = 0;
static Rocket rockets[MAX_ROCKETS];
static uint32_t nextRocketAt = 0;
static const uint16_t FIRE_COLORS[] = {
  TFT_CYAN, TFT_MAGENTA, TFT_YELLOW, TFT_WHITE, TFT_ORANGE, TFT_GREENYELLOW, TFT_SKYBLUE
};
static const int FIRE_COLOR_COUNT = sizeof(FIRE_COLORS) / sizeof(FIRE_COLORS[0]);
static const float FIRE_POWERS[] = {0.4f, 0.8f, 1.6f};
static const int FIRE_POWER_COUNT = sizeof(FIRE_POWERS) / sizeof(FIRE_POWERS[0]);

// GIF 文件与播放
static const char* GIF_PATH = "/tank.gif";
static const char* GIF_TMP_PATH = "/tank.tmp";
static const uint32_t GIF_MAX_BYTES = 4UL * 1024UL * 1024UL;
static AnimatedGIF gif;
static File gifPlaybackFile;
static File gifUploadFile;
static bool gifFileExists = false;
static uint32_t gifFileSize = 0;
static bool gifOpen = false;
static bool gifUploadRejected = false;
static bool gifUploadTooLarge = false;
static bool gifUploadComplete = false;
static uint32_t gifUploadBytes = 0;
static int gifXOffset = 0;
static int gifYOffset = 0;
static int gifWidth = 0;
static int gifHeight = 0;
static uint32_t gifNextFrameAt = 0;
static int gifMsgState = 0;
static uint32_t gifFrameCount = 0;
static uint32_t gifFpsStart = 0;

// 静态图片：最多 IMAGE_MAX_COUNT 张，存 /img0.img … /img11.img。
// 旧版单张 /tank.img 启动时自动迁移到第一个空槽。
static const char* IMAGE_TMP_PATH = "/tank.tmp2";
static const char* IMAGE_LEGACY_PATH = "/tank.img";
static const uint32_t IMAGE_MAX_BYTES = 4UL * 1024UL * 1024UL;
static const int IMAGE_MAX_DIM = 2048;
static const int IMAGE_MAX_COUNT = 12;
static File imageUploadFile;
struct ImageSlot {
  bool exists;
  uint32_t size;
  int width;
  int height;
  uint8_t format; // 1=JPG, 2=PNG
};
static ImageSlot imageSlots[IMAGE_MAX_COUNT];
static int imageCount = 0;
static int imageIndex = 0;  // 当前显示的图片（指向 exists 的槽位），-1 表示没有图片
static bool imageNeedsDraw = false;
static bool imageUploadRejected = false;
static bool imageUploadTooLarge = false;
static bool imageUploadComplete = false;
static uint32_t imageUploadBytes = 0;
static String imagePathOf(int i) {
  return String("/img") + String(i) + ".img";
}
static int imageFreeSlot() {
  for (int i = 0; i < IMAGE_MAX_COUNT; ++i) if (!imageSlots[i].exists) return i;
  return -1;
}
static int imageFirstExisting() {
  for (int i = 0; i < IMAGE_MAX_COUNT; ++i) if (imageSlots[i].exists) return i;
  return -1;
}
// 从 from 开始沿 dir 方向找下一张存在的图片（循环回到开头）。
static int imageNextExisting(int from, int dir) {
  for (int k = 1; k <= IMAGE_MAX_COUNT; ++k) {
    int i = ((from + dir * k) % IMAGE_MAX_COUNT + IMAGE_MAX_COUNT) % IMAGE_MAX_COUNT;
    if (imageSlots[i].exists) return i;
  }
  return -1;
}

// 手机手写自定义图 + 笔画回放
static const char* CUSTOM_PATH = "/tank.draw";
static const char* CUSTOM_TMP_PATH = "/tank.tmp3";
static const char* CUSTOM_STROKES_PATH = "/tank.strokes";
static const char* CUSTOM_STROKES_TMP_PATH = "/tank.stk.tmp";
static const uint32_t CUSTOM_MAX_BYTES = 4UL * 1024UL * 1024UL;
static const uint32_t CUSTOM_STROKES_MAX_BYTES = 64UL * 1024UL;
static const int CUSTOM_MAX_DIM = 2048;
static const uint16_t CUSTOM_MAX_STROKES = 1024;
static const uint16_t CUSTOM_MAX_POINTS = 10000;
static const uint32_t CUSTOM_REPLAY_DELAY_MS = 1000;
static const uint32_t CUSTOM_REPLAY_POINT_MS = 12;
static const uint32_t CUSTOM_REPLAY_STROKE_PAUSE_MS = 150;
static File customPngUploadFile;
static File customStrokesUploadFile;
static bool customFileExists = false;
static uint32_t customFileSize = 0;
static bool customStrokesExists = false;
static uint32_t customStrokesSize = 0;
static uint16_t customStrokesCount = 0;
static uint16_t customStrokesPoints = 0;
static bool customUploadSessionActive = false;
static bool customUploadRejected = false;
static bool customPngTooLarge = false;
static bool customStrokesTooLarge = false;
static bool customPngComplete = false;
static bool customStrokesComplete = false;
static bool customPngPresent = false;
static bool customStrokesPresent = false;
static uint32_t customPngUploadBytes = 0;
static uint32_t customStrokesUploadBytes = 0;
static int customWidth = 0;
static int customHeight = 0;
static uint8_t customFormat = 0;

enum CustomReplayState : uint8_t {
  CUSTOM_REPLAY_IDLE = 0,
  CUSTOM_REPLAY_WAIT = 1,
  CUSTOM_REPLAY_PLAY = 2,
  CUSTOM_REPLAY_DONE = 3
};
static uint8_t customReplayState = CUSTOM_REPLAY_IDLE;
static uint32_t customReplayAt = 0;
static uint32_t customReplayNextPointAt = 0;
static File customReplayFile;
static uint16_t customReplayStrokeTotal = 0;
static uint16_t customReplayStrokeIndex = 0;
static uint16_t customReplayPointsLeft = 0;
static bool customReplayInStroke = false;
static bool customReplayHasPrev = false;
static int customReplayPrevX = 0;
static int customReplayPrevY = 0;

// 网页实时预览（自定义模式不使用）
static const int PREVIEW_W = 120;
static const int PREVIEW_H = 120;
static const size_t PREVIEW_BYTES = PREVIEW_W * PREVIEW_H * sizeof(uint16_t);
static uint16_t* previewBuffer = nullptr;
static uint16_t* previewBuffer2 = nullptr;

static WebServer server(80);
static WebServer previewServer(81);
static bool previewTaskStarted = false;
static DNSServer dnsServer;
static bool webStarted = false;
static bool apConfigActive = false;
static bool staServicesStarted = false;
static bool wifiRetrySta = false;
static bool wifiConnecting = false;    // 后台连接中（setup 发起，loop 收尾）
static uint32_t wifiConnectStart = 0;  // 本轮连接发起时刻
static bool bootLocateDone = false;    // 开机 IP 定位只做一次
static uint32_t lastReconnect = 0;
static uint32_t wifiRebootAt = 0;
static const char* AP_SSID = "CyberTank-Setup";

// ----------------------------- 手机网页 -----------------------------
#include "web_page.h"

// ----------------------------- 天气 -----------------------------
static const char* modeName(int m) {
  if (m == MODE_CLOCK) return "时间天气";
  if (m == MODE_FIREWORKS) return "烟花";
  if (m == MODE_GIF) return "GIF";
  if (m == MODE_IMAGE) return "图片";
  if (m == MODE_CUSTOM) return "自定义";
  if (m == MODE_SHARK) return "鲨鱼";
  if (m == MODE_JELLY) return "水母";
  if (m == MODE_MANTA) return "蝠鲼";
  if (m == MODE_TURTLE) return "海龟";
  return "鱼缸";
}

static const char* weekdayName(int wd) {
  static const char* names[] = {"周日", "周一", "周二", "周三", "周四", "周五", "周六"};
  return (wd >= 0 && wd < 7) ? names[wd] : "--";
}

static bool isRainCode(int code) {
  return (code >= 51 && code <= 67) || (code >= 80 && code <= 82) || code >= 95;
}

static bool isSnowCode(int code) {
  return (code >= 71 && code <= 77) || (code >= 85 && code <= 86);
}

static bool hasPrecipitation() {
  return weatherLocationValid && weatherValid && (isRainCode(weatherCode) || isSnowCode(weatherCode));
}

static String provinceLabelFromChinese(const String& text) {
  for (int i = 0; i < PROVINCE_COUNT; ++i) {
    if (text.indexOf(PROVINCES[i].zh) >= 0) return String(PROVINCES[i].en);
  }
  return "CHINA";
}

static void saveLocation() {
  prefs.putFloat("lat", weatherLat);
  prefs.putFloat("lon", weatherLon);
  prefs.putString("locName", locationName);
  prefs.putString("locLabel", locationLabel);
  prefs.putBool("locValid", weatherLocationValid);
}

static void loadLocation() {
  weatherLat = prefs.getFloat("lat", 0.0f);
  weatherLon = prefs.getFloat("lon", 0.0f);
  locationName = prefs.getString("locName", "未设置");
  locationLabel = prefs.getString("locLabel", "AUTO");
  weatherLocationValid = prefs.getBool("locValid", false);
}

// ----------------------------- 地址列表 -----------------------------
static void loadSavedLocations() {
  savedLocationCount = prefs.getUChar("locListCount", 0);
  if (savedLocationCount > LOCATION_MAX) savedLocationCount = 0;
  for (int i = 0; i < savedLocationCount; ++i) {
    String key = "locList" + String(i);
    String blob = prefs.getString(key.c_str(), "");
    // blob 格式：name|lat|lon
    int p1 = blob.indexOf('|');
    int p2 = blob.lastIndexOf('|');
    if (p1 < 0 || p2 <= p1) { savedLocationCount = i; break; }
    strncpy(savedLocations[i].name, blob.substring(0, p1).c_str(), 47);
    savedLocations[i].name[47] = 0;
    savedLocations[i].lat = blob.substring(p1 + 1, p2).toFloat();
    savedLocations[i].lon = blob.substring(p2 + 1).toFloat();
  }
  savedLocationIndex = 0;
  locationAutoRotate = prefs.getBool("locRotate", false);
  Serial.printf("Location list: %d saved, rotate=%s\n",
                savedLocationCount, locationAutoRotate ? "on" : "off");
}

static void saveSavedLocations() {
  prefs.putUChar("locListCount", (uint8_t)savedLocationCount);
  for (int i = 0; i < savedLocationCount; ++i) {
    String key = "locList" + String(i);
    String blob = String(savedLocations[i].name) + "|" +
                  String(savedLocations[i].lat, 4) + "|" +
                  String(savedLocations[i].lon, 4);
    prefs.putString(key.c_str(), blob);
  }
}

// 切换到列表中的某个地址：更新当前坐标，清天气缓存触发重新获取。
static void selectLocation(int idx) {
  if (idx < 0 || idx >= savedLocationCount) return;
  savedLocationIndex = idx;
  locationName = savedLocations[idx].name;
  locationLabel = "AUTO";
  weatherLat = savedLocations[idx].lat;
  weatherLon = savedLocations[idx].lon;
  weatherLocationValid = true;
  weatherValid = false;
  lastWeatherOk = 0;
  lastWeatherAttempt = 0;
  locationRotateAt = millis() + LOCATION_AUTO_ROTATE_MS;
  if (currentMode == MODE_CLOCK) lastClockDraw = 0;
  Serial.printf("Location switched to %d: %s\n", idx, locationName.c_str());
}

// 下一个地址（循环）。列表为空时不动。
static bool nextLocation() {
  if (savedLocationCount == 0) return false;
  selectLocation((savedLocationIndex + 1) % savedLocationCount);
  return true;
}

// 时钟模式下的周期轮播；按键切换后重新计时。
static void maybeRotateLocation() {
  if (!locationAutoRotate || savedLocationCount < 2) return;
  if (currentMode != MODE_CLOCK) return;
  if ((int32_t)(millis() - locationRotateAt) < 0) return;
  nextLocation();
}

// 用当前公网 IP 做省份级定位。移动网络的 IP 常被注册到运营商节点，
// 所以这里只把省份作为自动定位结果，城市需要用户自己查询。
static bool locateByIP() {
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("IP location: no WiFi");
    return false;
  }

  WiFiClientSecure client;
  client.setInsecure();
  HTTPClient http;
  http.setTimeout(8000);
  if (!http.begin(client, "https://ipwho.is/?lang=zh-CN")) {
    Serial.println("IP location: begin failed");
    return false;
  }
  int code = http.GET();
  if (code != HTTP_CODE_OK) {
    Serial.printf("IP location: HTTP %d\n", code);
    http.end();
    return false;
  }
  String payload = http.getString();
  http.end();

  DynamicJsonDocument doc(4096);
  DeserializationError err = deserializeJson(doc, payload);
  if (err) {
    Serial.printf("IP location: JSON %s\n", err.c_str());
    return false;
  }
  if (!(doc["success"] | false)) {
    Serial.println("IP location: service returned failure");
    return false;
  }

  float lat = doc["latitude"] | 0.0f;
  float lon = doc["longitude"] | 0.0f;
  String region = doc["region"] | "";
  String city = doc["city"] | "";
  String country = doc["country"] | "";
  // 国内 IP 时 ipwho.is 的 city 通常已经是“北京市”“郑州市”这种带市的名称，
  // 有 city 就优先用它（比省级 region 更精确），否则退回 region/country。
  String name = city.length() ? city : (region.length() ? region : country);
  if (name.length() == 0) {
    Serial.println("IP location: empty name");
    return false;
  }

  locationName = name;
  locationLabel = provinceLabelFromChinese(name);
  weatherLat = lat;
  weatherLon = lon;
  weatherLocationValid = true;
  weatherValid = false;
  lastWeatherAttempt = 0;
  if (currentMode == MODE_CLOCK) lastClockDraw = 0;
  saveLocation();
  Serial.printf("IP location: %s, %.2f, %.2f\n", locationName.c_str(), weatherLat, weatherLon);
  return true;
}

static void initRainDrops() {
  for (int i = 0; i < 80; ++i) {
    rainDrops[i].x = random(0, 240);
    rainDrops[i].y = random(-20, 240);
    rainDrops[i].len = random(6, 15);
    rainDrops[i].speed = random(4, 10);
  }
  rainDropsReady = true;
}

static void drawPrecipitation() {
  if (!hasPrecipitation()) return;
  if (!rainDropsReady) initRainDrops();

  bool snow = isSnowCode(weatherCode);
  // 雨的强度分三档：毛雨(51-57/80)、中雨(61/63/66/81)、大雨及以上(65/82/雷暴)。
  bool drizzle = (weatherCode >= 51 && weatherCode <= 57) || weatherCode == 80;
  bool heavy = weatherCode == 65 || weatherCode == 82 || weatherCode >= 95;
  int count = snow ? (weatherCode >= 73 ? 55 : 38)
                   : (drizzle ? 30 : (heavy ? 80 : 52));
  // 小雨近垂直慢落，大雨斜且快；斜度用每条雨丝自己的 x 步长表达。
  int maxSpeed = drizzle ? 7 : (heavy ? 14 : 10);
  int maxLen = drizzle ? 8 : (heavy ? 15 : 12);
  int slant = drizzle ? 1 : (heavy ? 3 : 2);
  uint16_t rainColor = heavy ? TFT_CYAN : (uint16_t)0x1B74;

  for (int i = 0; i < count; ++i) {
    RainDrop &d = rainDrops[i];
    if (snow) {
      d.y += 1;
      if (d.y > 242) {
        d.y = -random(0, 20);
        d.x = random(0, 240);
      }
      screenSprite.fillCircle(d.x, d.y, 1, TFT_WHITE);
    } else {
      if (d.speed > maxSpeed) d.speed = maxSpeed;
      if (d.len > maxLen) d.len = maxLen;
      d.y += d.speed;
      d.x -= (i % 3 == 0) ? slant : (slant > 1 ? 1 : 0);
      if (d.x < -4) d.x += 244;
      if (d.y > 245) {
        d.y = -random(0, 25);
        d.x = random(0, 240);
      }
      screenSprite.drawLine(d.x, d.y, d.x - slant, d.y + d.len, rainColor);
    }
  }
}

static void drawSun(int x, int y) {
  screenSprite.fillCircle(x, y, 12, TFT_YELLOW);
  for (int i = 0; i < 8; ++i) {
    float a = i * 0.785398f;
    int x1 = x + (int)(cosf(a) * 17);
    int y1 = y + (int)(sinf(a) * 17);
    int x2 = x + (int)(cosf(a) * 22);
    int y2 = y + (int)(sinf(a) * 22);
    screenSprite.drawLine(x1, y1, x2, y2, TFT_ORANGE);
  }
}

static void drawCloud(int x, int y) {
  screenSprite.fillCircle(x - 14, y + 2, 10, TFT_LIGHTGREY);
  screenSprite.fillCircle(x + 14, y + 2, 11, TFT_LIGHTGREY);
  screenSprite.fillCircle(x, y - 7, 14, TFT_LIGHTGREY);
  screenSprite.fillRect(x - 24, y + 2, 48, 12, TFT_LIGHTGREY);
}

// 雨丝数量/长度按强度分档：小雨 2 条短、中雨 3 条、大雨 5 条长。
static void drawRainStreaks(int x, int y, int code) {
  bool drizzle = (code >= 51 && code <= 57) || code == 80;
  bool moderate = code == 81 || code == 61 || code == 63 || code == 66;
  int n = drizzle ? 2 : (moderate ? 3 : 5);
  int len = drizzle ? 7 : (moderate ? 10 : 14);
  uint16_t color = drizzle ? (uint16_t)0x5F1F : TFT_CYAN;
  int span = (n <= 2) ? 12 : (n == 3) ? 18 : 24;
  for (int k = 0; k < n; ++k) {
    int i = (n == 1) ? 0 : -span + k * (2 * span) / (n - 1);
    screenSprite.drawLine(x + i, y + 20, x + i - 3, y + 20 + len, color);
  }
}

static void drawLightning(int x, int y) {
  screenSprite.fillTriangle(x - 6, y + 18, x + 6, y + 18, x - 2, y + 28, TFT_YELLOW);
  screenSprite.fillTriangle(x - 2, y + 28, x + 6, y + 28, x + 2, y + 39, TFT_YELLOW);
}

static void drawWeatherIcon(int x, int y, int code) {
  if (code == 0) {
    drawSun(x, y);
    return;
  }
  if (code == 1 || code == 2) {
    drawSun(x + 10, y - 10);
    drawCloud(x, y + 4);
    return;
  }
  drawCloud(x, y);
  if (code == 45 || code == 48) {
    for (int i = -2; i <= 2; ++i) screenSprite.drawLine(x - 22, y + 22 + i * 5, x + 22, y + 22 + i * 5, TFT_LIGHTGREY);
  } else if ((code >= 51 && code <= 57) || (code >= 61 && code <= 67) || (code >= 80 && code <= 82)) {
    drawRainStreaks(x, y, code);
  } else if ((code >= 71 && code <= 77) || (code >= 85 && code <= 86)) {
    int n = (code == 71 || code == 85) ? 2 : 3;  // 小雪 2 粒，中大雪 3 粒
    for (int k = 0; k < n; ++k) {
      int i = (n == 2) ? (k == 0 ? -12 : 12) : (k - 1) * 12;
      screenSprite.fillCircle(x + i, y + 22, 2, TFT_WHITE);
      screenSprite.fillCircle(x + i, y + 29, 2, TFT_WHITE);
    }
  } else if (code >= 95) {
    drawLightning(x - 10, y);          // 左侧闪电
    drawRainStreaks(x + 10, y, 65);    // 右侧大雨丝，云稍偏移让出闪电位置
  }
}

static bool fetchWeather() {
  if (WiFi.status() != WL_CONNECTED) return false;
  if (!weatherLocationValid) return false;

  WiFiClientSecure client;
  client.setInsecure();
  HTTPClient http;
  http.setTimeout(8000);

  char url[320];
  snprintf(url, sizeof(url),
           "https://api.open-meteo.com/v1/forecast?"
           "latitude=%.2f&longitude=%.2f"
           "&current=temperature_2m,relative_humidity_2m,weather_code"
           "&daily=temperature_2m_max,temperature_2m_min,weather_code"
           "&timezone=Asia%%2FShanghai&forecast_days=1",
           weatherLat, weatherLon);

  if (!http.begin(client, url)) {
    Serial.println("Weather: http.begin failed");
    return false;
  }
  int code = http.GET();
  if (code != HTTP_CODE_OK) {
    Serial.printf("Weather: HTTP %d\n", code);
    http.end();
    return false;
  }
  String payload = http.getString();
  http.end();

  DynamicJsonDocument doc(2048);
  DeserializationError err = deserializeJson(doc, payload);
  if (err) {
    Serial.printf("Weather: JSON %s\n", err.c_str());
    return false;
  }

  JsonObject current = doc["current"];
  JsonObject daily = doc["daily"];
  if (current.isNull() || daily.isNull()) return false;

  weatherTemp = current["temperature_2m"].as<float>();
  weatherHumidity = current["relative_humidity_2m"].as<int>();
  weatherCode = current["weather_code"].as<int>();
  JsonArray tmax = daily["temperature_2m_max"];
  JsonArray tmin = daily["temperature_2m_min"];
  if (tmax.isNull() || tmin.isNull() || tmax.size() == 0 || tmin.size() == 0) return false;
  weatherTmax = tmax[0].as<float>();
  weatherTmin = tmin[0].as<float>();
  weatherValid = true;
  lastWeatherOk = millis();
  Serial.printf("Weather: %.1fC code=%d hum=%d max=%.1f min=%.1f\n",
                weatherTemp, weatherCode, weatherHumidity, weatherTmax, weatherTmin);
  return true;
}

static void maybeFetchWeather() {
  if (WiFi.status() != WL_CONNECTED) return;
  if (!weatherLocationValid) return;
  bool stale = !weatherValid || (lastWeatherOk && millis() - lastWeatherOk > 900000UL);
  if (!stale) return;
  if (lastWeatherAttempt != 0 && millis() - lastWeatherAttempt < 60000UL) return;
  lastWeatherAttempt = millis();
  fetchWeather();
}

static void updateClock() {
  maybeFetchWeather();

  screenSprite.fillScreen(TFT_BLACK);

  struct tm tm;
  if (!getLocalTime(&tm, 0)) {
    screenSprite.setFont(&fonts::Font2);
    screenSprite.setTextSize(1);
    screenSprite.setTextColor(TFT_CYAN, TFT_BLACK);
    screenSprite.drawCentreString("CYBER TANK", 120, 64, &fonts::Font2);
    screenSprite.setTextColor(TFT_LIGHTGREY, TFT_BLACK);
    screenSprite.drawCentreString("WAITING FOR TIME SYNC", 120, 98, &fonts::Font2);
    screenSprite.drawCentreString("check WiFi / hotspot", 120, 128, &fonts::Font2);
    screenSprite.pushSprite(0, 0);
    return;
  }

  // 雨/雪粒子在文字下方，做成真正的动态天气背景
  drawPrecipitation();

  // 雷暴：随机闪电——全屏叠加一帧淡白，再隔 1~6 秒随机来一下
  if (weatherValid && weatherCode >= 95) {
    static uint32_t nextFlashAt = 0;
    static uint8_t flashFrames = 0;
    uint32_t now = millis();
    if (flashFrames > 0) {
      --flashFrames;
      for (int i = 0; i < 240 * 240; ++i) {
        // 直接提亮 RGB565 的各通道，给整屏加一层淡白闪
        uint16_t v = frame[i];
        uint16_t r = (v >> 11) & 0x1F, g = (v >> 5) & 0x3F, b = v & 0x1F;
        r += (31 - r) >> 2; g += (63 - g) >> 2; b += (31 - b) >> 2;
        frame[i] = (r << 11) | (g << 5) | b;
      }
    } else if (now >= nextFlashAt) {
      flashFrames = 2;  // 闪两帧（约 200ms）
      nextFlashAt = now + random(1000, 6000);
    }
  }

  // 日期 + 中文星期：数字用 Font4（比原来的 Font2 大），汉字用 efontCN_16，
  // 手动计算总宽度让整行真正居中。
  char dateBuf[16];
  snprintf(dateBuf, sizeof(dateBuf), "%04d-%02d-%02d",
           tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
  const char* week = weekdayName(tm.tm_wday);
  int dateW = (int)strlen(dateBuf) * 14;  // Font4 每字符 14px
  int weekW = 16 * 2;                      // efontCN_16 全角 16px × 2 个汉字
  int dateTotal = dateW + 6 + weekW;
  int dateX = 120 - dateTotal / 2;
  screenSprite.setTextSize(1);
  screenSprite.setTextColor(TFT_LIGHTGREY, TFT_BLACK);
  screenSprite.drawString(dateBuf, dateX, 34, &fonts::Font4);
  screenSprite.drawString(week, dateX + dateW + 6, 34 + 5, &fonts::efontCN_16);

  // 时间：时:分:秒
  char timeBuf[10];
  strftime(timeBuf, sizeof(timeBuf), "%H:%M:%S", &tm);
  screenSprite.setFont(&fonts::Font4);
  screenSprite.setTextSize(2);
  screenSprite.setTextColor(TFT_CYAN, TFT_BLACK);
  screenSprite.drawCentreString(timeBuf, 120, 68, &fonts::Font4);

  if (!weatherValid) {
    screenSprite.setFont(&fonts::efontCN_16);
    screenSprite.setTextSize(1);
    screenSprite.setTextColor(TFT_LIGHTGREY, TFT_BLACK);
    screenSprite.drawCentreString("天气未就绪", 120, 130, &fonts::efontCN_16);
    screenSprite.drawCentreString(locationName.c_str(), 120, 178, &fonts::efontCN_16);
    screenSprite.pushSprite(0, 0);
    return;
  }

  drawWeatherIcon(58, 148, weatherCode);

  // 温度：数字用 Font4 ×2（高约 48px），℃ 与数字同行平行放置：
  // C 弧直径 24px（约数字高度一半），垂直中线与数字对齐，不是上标。
  char tempNum[8];
  snprintf(tempNum, sizeof(tempNum), "%.0f", weatherTemp);
  // 四舍五入到 -0 时显示 0（-0.4℃ 不该显示成 “-0”）
  if (strcmp(tempNum, "-0") == 0) strcpy(tempNum, "0");
  int numW = (int)strlen(tempNum) * 28;  // Font4 × textSize 2
  screenSprite.setFont(&fonts::Font4);
  screenSprite.setTextSize(2);
  screenSprite.setTextColor(TFT_WHITE, TFT_BLACK);
  // ℃ 宽度：° 点区 10 + C 弧直径 24
  int degW = 34;
  int tempTotal = numW + 6 + degW;
  int tempX = 168 - tempTotal / 2;
  screenSprite.drawString(tempNum, tempX, 122, &fonts::Font4);

  // ℃ 与数字垂直居中：数字中线 y = 122+24 = 146，C 弧圆心也在 146。
  // ° 在 C 左上（° 在前的 ℃ 排式）。
  int ccx = tempX + numW + 6 + 10 + 12;  // 6 间距 + ° 区 10 + C 半径 12
  int ccy = 122 + 24;
  for (int a = 35; a <= 325; ++a) {   // 开口朝右的 C（y 向下：90°=下、270°=上）
    float rad = a * 0.0174533f;
    for (int t = -1; t <= 1; ++t) {    // 3px 笔画
      int px = ccx + (int)((12 + t) * cosf(rad));
      int py = ccy + (int)((12 + t) * sinf(rad));
      if (px >= 0 && px < 240 && py >= 0 && py < 240)
        screenSprite.drawPixel(px, py, TFT_WHITE);
    }
  }
  // °：小实心圆，C 左上方
  int ox2 = ccx - 16, oy2 = ccy - 8;
  screenSprite.fillCircle(ox2, oy2, 3, TFT_WHITE);

  // 底部：中文地点，单独居中（不再拼湿度）
  screenSprite.setFont(&fonts::efontCN_16);
  screenSprite.setTextSize(1);
  screenSprite.setTextColor(TFT_LIGHTGREY, TFT_BLACK);
  screenSprite.drawCentreString(locationName.c_str(), 120, 194, &fonts::efontCN_16);

  screenSprite.pushSprite(0, 0);
}

// ----------------------------- 烟花 -----------------------------
static uint16_t scaleBrightness(uint16_t c, uint8_t num, uint8_t den) {
  if (den == 0) return 0;
  uint16_t r = (c >> 11) & 0x1F;
  uint16_t g = (c >> 5) & 0x3F;
  uint16_t b = c & 0x1F;
  r = r * num / den;
  g = g * num / den;
  b = b * num / den;
  return (uint16_t)((r << 11) | (g << 5) | b);
}

static void spawnRocket() {
  for (int i = 0; i < MAX_ROCKETS; ++i) {
    if (rockets[i].active) continue;
    rockets[i].x = random(35, 206);
    rockets[i].y = 246.0f;
    rockets[i].vy = -random(5, 8);
    rockets[i].targetY = random(38, 126);
    rockets[i].power = FIRE_POWERS[random(0, FIRE_POWER_COUNT)];
    rockets[i].color = FIRE_COLORS[random(0, FIRE_COLOR_COUNT)];
    rockets[i].active = true;
    return;
  }
}

static void explode(float x, float y, uint16_t baseColor, float power) {
  int count = 34 + (int)(48.0f * power);
  float radiusScale = 0.55f + power * 0.35f;
  float lifeScale = 0.85f + power * 0.15f;
  for (int i = 0; i < count && sparkCount < MAX_SPARKS; ++i) {
    float angle = (i * 6.2831853f) / count + ((random(0, 101) - 50) * 0.0035f);
    float speed = (random(10, 43) / 10.0f) * radiusScale;
    if (i % 5 == 0) speed *= 0.55f;
    Spark &s = sparks[sparkCount++];
    s.x = x;
    s.y = y;
    s.vx = cosf(angle) * speed;
    s.vy = sinf(angle) * speed;
    s.life = random(26, 56) * lifeScale;
    s.maxLife = s.life;
    s.color = (i % 6 == 0) ? TFT_WHITE : baseColor;
    if (i % 8 == 0) s.size = 2;
    else s.size = 1;
  }
}

static void initFireworks() {
  sparkCount = 0;
  for (int i = 0; i < MAX_ROCKETS; ++i) rockets[i].active = false;
  lastFireworksDraw = 0;
  spawnRocket();
  spawnRocket();
  nextRocketAt = millis() + random(250, 650);
  screenSprite.fillScreen(TFT_BLACK);
}

static void updateFireworks() {
  uint32_t now = millis();
  if (lastFireworksDraw != 0 && now - lastFireworksDraw < 40) return;
  lastFireworksDraw = now;

  screenSprite.fillScreen(TFT_BLACK);

  if (now >= nextRocketAt) {
    spawnRocket();
    nextRocketAt = now + random(650, 1450);
  }

  for (int i = 0; i < MAX_ROCKETS; ++i) {
    Rocket &r = rockets[i];
    if (!r.active) continue;
    r.y += r.vy;
    screenSprite.drawLine((int)r.x, (int)r.y, (int)r.x, (int)r.y + 12,
                          scaleBrightness(r.color, 110, 255));
    screenSprite.fillCircle((int)r.x, (int)r.y, 1, TFT_WHITE);
    if (r.y <= r.targetY) {
      explode(r.x, r.y, r.color, r.power);
      r.active = false;
    }
  }

  for (int i = 0; i < sparkCount;) {
    Spark &s = sparks[i];
    s.x += s.vx;
    s.y += s.vy;
    s.vy += 0.045f;
    s.vx *= 0.992f;
    s.vy *= 0.992f;
    if (s.life > 0) --s.life;
    if (s.life == 0) {
      sparks[i] = sparks[--sparkCount];
      continue;
    }
    uint16_t c = scaleBrightness(s.color, s.life, s.maxLife);
    screenSprite.drawLine((int)(s.x - s.vx * 3.0f), (int)(s.y - s.vy * 3.0f),
                          (int)s.x, (int)s.y, c);
    screenSprite.fillCircle((int)s.x, (int)s.y, s.size, c);
    ++i;
  }

  screenSprite.pushSprite(0, 0);
}

// ----------------------------- GIF -----------------------------
static void* gifOpenFile(const char* fname, int32_t* pSize) {
  gifPlaybackFile = FFat.open(fname, FILE_READ);
  if (!gifPlaybackFile) return nullptr;
  *pSize = gifPlaybackFile.size();
  return &gifPlaybackFile;
}

static void gifCloseFile(void* pHandle) {
  File* f = static_cast<File*>(pHandle);
  if (f) f->close();
}

static int32_t gifReadFile(GIFFILE* pFile, uint8_t* pBuf, int32_t iLen) {
  File* f = static_cast<File*>(pFile->fHandle);
  if (!f) return 0;
  int32_t remaining = pFile->iSize - pFile->iPos;
  if (remaining <= 0) return 0;
  if (iLen > remaining) iLen = remaining;
  int32_t n = f->read(pBuf, iLen);
  pFile->iPos = f->position();
  return n;
}

static int32_t gifSeekFile(GIFFILE* pFile, int32_t iPosition) {
  File* f = static_cast<File*>(pFile->fHandle);
  if (!f) return 0;
  f->seek(iPosition);
  pFile->iPos = f->position();
  return pFile->iPos;
}

static void gifDraw(GIFDRAW* pDraw) {
  if (!frame) return;
  int y = gifYOffset + pDraw->iY + pDraw->y;
  if (y < 0 || y >= 240) return;
  int baseX = gifXOffset + pDraw->iX;
  int width = pDraw->iWidth;
  if (width <= 0 || (baseX >= 240) || (baseX + width <= 0)) return;

  uint8_t* s = pDraw->pPixels;
  uint16_t* pal = pDraw->pPalette;

  if (pDraw->ucDisposalMethod == 2) {
    for (int x = 0; x < width; ++x) {
      if (s[x] == pDraw->ucTransparent) s[x] = pDraw->ucBackground;
    }
    pDraw->ucHasTransparency = 0;
  }

  if (pDraw->ucHasTransparency) {
    uint8_t trans = pDraw->ucTransparent;
    for (int x = 0; x < width; ++x) {
      if (s[x] == trans) continue;
      int px = baseX + x;
      if (px >= 0 && px < 240) frame[y * 240 + px] = pal[s[x]];
    }
  } else {
    for (int x = 0; x < width; ++x) {
      int px = baseX + x;
      if (px >= 0 && px < 240) frame[y * 240 + px] = pal[s[x]];
    }
  }
}

static void stopGif() {
  if (gifOpen) {
    gif.close();
    gifOpen = false;
  }
  gifNextFrameAt = 0;
}

static bool startGif() {
  if (gifOpen) return true;
  if (!gifFileExists || !FFat.exists(GIF_PATH)) return false;

  gif.begin(LITTLE_ENDIAN_PIXELS);
  if (!gif.open(GIF_PATH, gifOpenFile, gifCloseFile, gifReadFile, gifSeekFile, gifDraw)) {
    Serial.println("GIF open failed");
    if (gifPlaybackFile) gifPlaybackFile.close();
    stopGif();
    return false;
  }
  gifWidth = gif.getCanvasWidth();
  gifHeight = gif.getCanvasHeight();
  if (gifWidth <= 0 || gifHeight <= 0 || gifWidth > 240 || gifHeight > 240) {
    Serial.printf("GIF invalid size %dx%d\n", gifWidth, gifHeight);
    stopGif();
    return false;
  }
  gifXOffset = (240 - gifWidth) / 2;
  gifYOffset = (240 - gifHeight) / 2;
  // 注意：AnimatedGIF 的 Turbo 模式在当前 raw line callback 用法下不会回调 GIFDraw，
  // 会导致整屏黑帧，因此这里不使用 Turbo buffer。
  memset(frame, 0, 240 * 240 * sizeof(uint16_t));
  gifOpen = true;
  gifNextFrameAt = 0;
  gifMsgState = 0;
  gifFrameCount = 0;
  gifFpsStart = millis();
  Serial.printf("GIF opened: %dx%d\n", gifWidth, gifHeight);
  return true;
}

static void drawGifMessage(const char* line1, const char* line2) {
  screenSprite.fillScreen(TFT_BLACK);
  screenSprite.setFont(&fonts::Font2);
  screenSprite.setTextSize(1);
  screenSprite.setTextColor(TFT_CYAN, TFT_BLACK);
  screenSprite.drawCentreString(line1, 120, 98, &fonts::Font2);
  screenSprite.setTextColor(TFT_LIGHTGREY, TFT_BLACK);
  screenSprite.drawCentreString(line2, 120, 124, &fonts::Font2);
  screenSprite.pushSprite(0, 0);
}

static void updateGif() {
  if (!gifFileExists) {
    if (gifMsgState != 1) {
      drawGifMessage("NO GIF", "upload in phone");
      gifMsgState = 1;
    }
    return;
  }
  if (!gifOpen) {
    if (!startGif()) {
      if (gifMsgState != 2) {
        drawGifMessage("GIF ERROR", "check file or size");
        gifMsgState = 2;
      }
      return;
    }
  }

  uint32_t now = millis();
  if (gifNextFrameAt != 0 && now < gifNextFrameAt) return;
  uint32_t frameStart = now;

  int delayMs = 0;
  if (gif.playFrame(true, &delayMs)) {
    tft.pushImage(0, 0, 240, 240, frame);
    if (delayMs < 10) delayMs = 10;
    if (delayMs > 250) delayMs = 250;
    // GIF 的 delay 是“帧开始到下一帧开始”的时间，解码和推屏时间已经花掉了，
    // 不能再额外多等一个完整 delay，否则实际帧率会明显低于 GIF 设定。
    gifNextFrameAt = frameStart + delayMs;
    ++gifFrameCount;
    if (now - gifFpsStart >= 5000) {
      Serial.printf("gif fps=%.1f\n", gifFrameCount * 1000.0f / (now - gifFpsStart));
      gifFrameCount = 0;
      gifFpsStart = now;
    }
  } else {
    stopGif();
    memset(frame, 0, 240 * 240 * sizeof(uint16_t));
  }
}

static void handleGifUpload() {
  HTTPUpload& upload = server.upload();
  if (upload.status == UPLOAD_FILE_START) {
    gifUploadComplete = false;
    gifUploadTooLarge = false;
    gifUploadBytes = 0;
    gifUploadRejected = gifFileExists || FFat.exists(GIF_PATH);
    if (gifUploadRejected) {
      Serial.printf("GIF upload rejected: already exists (%s)\n", upload.filename.c_str());
      return;
    }
    Serial.printf("GIF upload start: %s (%u bytes)\n", upload.filename.c_str(), (unsigned)upload.totalSize);
    FFat.remove(GIF_TMP_PATH);
    gifUploadFile = FFat.open(GIF_TMP_PATH, FILE_WRITE);
    if (!gifUploadFile) {
      gifUploadRejected = true;
      return;
    }
  } else if (upload.status == UPLOAD_FILE_WRITE) {
    if (gifUploadRejected || !gifUploadFile) return;
    if (gifUploadBytes + upload.currentSize > GIF_MAX_BYTES) {
      gifUploadTooLarge = true;
      return;
    }
    gifUploadFile.write(upload.buf, upload.currentSize);
    gifUploadBytes += upload.currentSize;
  } else if (upload.status == UPLOAD_FILE_END) {
    if (gifUploadFile) gifUploadFile.close();
    gifUploadComplete = true;
    Serial.printf("GIF upload bytes: %u\n", (unsigned)gifUploadBytes);
  } else if (upload.status == UPLOAD_FILE_ABORTED) {
    if (gifUploadFile) gifUploadFile.close();
    if (!gifUploadRejected) FFat.remove(GIF_TMP_PATH);
    gifUploadRejected = true;
  }
}

static void handleGifUploadDone() {
  if (gifUploadRejected) {
    server.send(409, "application/json; charset=utf-8",
                "{\"ok\":false,\"error\":\"已有一个 GIF，请先删除\"}");
    return;
  }
  if (gifUploadTooLarge) {
    FFat.remove(GIF_TMP_PATH);
    server.send(413, "application/json; charset=utf-8",
                "{\"ok\":false,\"error\":\"GIF 超过 4MB\"}");
    return;
  }
  if (!gifUploadComplete) {
    FFat.remove(GIF_TMP_PATH);
    server.send(400, "application/json; charset=utf-8",
                "{\"ok\":false,\"error\":\"上传未完成\"}");
    return;
  }

  File f = FFat.open(GIF_TMP_PATH, FILE_READ);
  if (!f) {
    server.send(500, "application/json; charset=utf-8",
                "{\"ok\":false,\"error\":\"找不到上传文件\"}");
    return;
  }
  uint8_t hdr[10] = {0};
  int n = f.read(hdr, 10);
  f.close();
  if (n < 10 ||
      (memcmp(hdr, "GIF87a", 6) != 0 && memcmp(hdr, "GIF89a", 6) != 0)) {
    FFat.remove(GIF_TMP_PATH);
    server.send(400, "application/json; charset=utf-8",
                "{\"ok\":false,\"error\":\"不是有效 GIF\"}");
    return;
  }
  int w = hdr[6] | (hdr[7] << 8);
  int h = hdr[8] | (hdr[9] << 8);
  if (w > 240 || h > 240) {
    FFat.remove(GIF_TMP_PATH);
    server.send(422, "application/json; charset=utf-8",
                "{\"ok\":false,\"error\":\"GIF 尺寸不能超过 240x240\"}");
    return;
  }
  if (FFat.exists(GIF_PATH)) {
    FFat.remove(GIF_TMP_PATH);
    server.send(409, "application/json; charset=utf-8",
                "{\"ok\":false,\"error\":\"已有一个 GIF，请先删除\"}");
    return;
  }
  if (!FFat.rename(GIF_TMP_PATH, GIF_PATH)) {
    FFat.remove(GIF_TMP_PATH);
    server.send(500, "application/json; charset=utf-8",
                "{\"ok\":false,\"error\":\"保存失败\"}");
    return;
  }
  gifFileExists = true;
  File cf = FFat.open(GIF_PATH, FILE_READ);
  if (cf) {
    gifFileSize = cf.size();
    cf.close();
  } else {
    gifFileSize = 0;
  }
  stopGif();
  gifMsgState = 0;
  gifNextFrameAt = 0;
  Serial.printf("GIF uploaded: %u bytes\n", (unsigned)gifFileSize);
  server.send(200, "application/json; charset=utf-8", "{\"ok\":true}");
}

static void handleGifDelete() {
  stopGif();
  if (FFat.exists(GIF_PATH)) FFat.remove(GIF_PATH);
  gifFileExists = false;
  gifFileSize = 0;
  gifMsgState = 0;
  gifNextFrameAt = 0;
  server.send(200, "application/json; charset=utf-8", "{\"ok\":true}");
}

// ----------------------------- 静态图片 -----------------------------
static int parseJpegDimensions(File& f, int& w, int& h) {
  f.seek(0);
  if (f.read() != 0xFF || f.read() != 0xD8) return 0;
  for (int guard = 0; guard < 10000; ++guard) {
    int c;
    do {
      c = f.read();
      if (c < 0) return 0;
    } while (c != 0xFF);
    do {
      c = f.read();
      if (c < 0) return 0;
    } while (c == 0xFF);
    if (c == 0xD8 || c == 0x01 || (c >= 0xD0 && c <= 0xD7)) continue;
    if (c == 0xD9 || c == 0xDA) return 0;
    int hi = f.read();
    int lo = f.read();
    if (hi < 0 || lo < 0) return 0;
    int len = (hi << 8) | lo;
    if (len < 2) return 0;
    if (c == 0xC0 || c == 0xC1 || c == 0xC2 || c == 0xC3 ||
        c == 0xC5 || c == 0xC6 || c == 0xC7 ||
        c == 0xC9 || c == 0xCA || c == 0xCB ||
        c == 0xCD || c == 0xCE || c == 0xCF) {
      int precision = f.read();
      int hh = (f.read() << 8) | f.read();
      int ww = (f.read() << 8) | f.read();
      if (precision < 0 || hh < 0 || ww < 0) return 0;
      w = ww;
      h = hh;
      return (w > 0 && h > 0);
    }
    if (!f.seek(f.position() + len - 2)) return 0;
  }
  return 0;
}

static int parseImageFile(const char* path, int& w, int& h) {
  File f = FFat.open(path, FILE_READ);
  if (!f) return 0;
  uint8_t sig[8] = {0};
  int n = f.read(sig, 8);
  int fmt = 0;
  if (n >= 8 && sig[0] == 0x89 && sig[1] == 0x50 && sig[2] == 0x4E && sig[3] == 0x47 &&
      sig[4] == 0x0D && sig[5] == 0x0A && sig[6] == 0x1A && sig[7] == 0x0A) {
    uint8_t ihdr[24] = {0};
    f.seek(0);
    if (f.read(ihdr, 24) == 24) {
      w = ((int)ihdr[16] << 24) | ((int)ihdr[17] << 16) | ((int)ihdr[18] << 8) | ihdr[19];
      h = ((int)ihdr[20] << 24) | ((int)ihdr[21] << 16) | ((int)ihdr[22] << 8) | ihdr[23];
      if (w > 0 && h > 0) fmt = 2;
    }
  } else if (n >= 2 && sig[0] == 0xFF && sig[1] == 0xD8) {
    if (parseJpegDimensions(f, w, h)) fmt = 1;
  }
  f.close();
  return fmt;
}

static void loadImageInfo() {
  imageCount = 0;
  imageIndex = -1;
  for (int i = 0; i < IMAGE_MAX_COUNT; ++i) {
    imageSlots[i].exists = false;
    imageSlots[i].size = 0;
    imageSlots[i].width = 0;
    imageSlots[i].height = 0;
    imageSlots[i].format = 0;
  }

  // 旧版单张 /tank.img 迁移到第一个空槽，升级固件后图片不丢。
  if (FFat.exists(IMAGE_LEGACY_PATH)) {
    int slot = imageFreeSlot();
    if (slot >= 0 && FFat.rename(IMAGE_LEGACY_PATH, imagePathOf(slot).c_str())) {
      Serial.printf("Image: migrated legacy file to slot %d\n", slot);
    } else {
      FFat.remove(IMAGE_LEGACY_PATH);
    }
  }

  for (int i = 0; i < IMAGE_MAX_COUNT; ++i) {
    String path = imagePathOf(i);
    if (!FFat.exists(path)) continue;
    int w = 0, h = 0;
    int fmt = parseImageFile(path.c_str(), w, h);
    if (fmt && w > 0 && h > 0 && w <= IMAGE_MAX_DIM && h <= IMAGE_MAX_DIM) {
      imageSlots[i].exists = true;
      imageSlots[i].format = (uint8_t)fmt;
      imageSlots[i].width = w;
      imageSlots[i].height = h;
      File f = FFat.open(path, FILE_READ);
      imageSlots[i].size = f ? f.size() : 0;
      if (f) f.close();
      ++imageCount;
    } else {
      Serial.println("Invalid image file, removing");
      FFat.remove(path);
    }
  }
  imageIndex = imageFirstExisting();
  Serial.printf("Images loaded: %d\n", imageCount);
}

static void drawImageMessage(const char* line1, const char* line2) {
  screenSprite.fillScreen(TFT_BLACK);
  screenSprite.setFont(&fonts::Font2);
  screenSprite.setTextSize(1);
  screenSprite.setTextColor(TFT_CYAN, TFT_BLACK);
  screenSprite.drawCentreString(line1, 120, 98, &fonts::Font2);
  screenSprite.setTextColor(TFT_LIGHTGREY, TFT_BLACK);
  screenSprite.drawCentreString(line2, 120, 124, &fonts::Font2);
  screenSprite.pushSprite(0, 0);
}

static void showImageOnce() {
  imageNeedsDraw = false;
  if (imageIndex < 0 || !imageSlots[imageIndex].exists) {
    drawImageMessage("NO IMAGE", "upload in phone");
    return;
  }

  const ImageSlot &slot = imageSlots[imageIndex];
  String path = imagePathOf(imageIndex);
  float scale = min(240.0f / slot.width, 240.0f / slot.height);
  int tw = (int)roundf(slot.width * scale);
  int th = (int)roundf(slot.height * scale);
  if (tw < 1) tw = 1;
  if (th < 1) th = 1;
  if (tw > 240) tw = 240;
  if (th > 240) th = 240;
  int x = (240 - tw) / 2;
  int y = (240 - th) / 2;

  screenSprite.fillScreen(TFT_BLACK);
  bool ok = false;
  if (slot.format == 1) {
    ok = screenSprite.drawJpgFile(FFat, path.c_str(), x, y, tw, th, 0, 0, scale, scale);
  } else if (slot.format == 2) {
    ok = screenSprite.drawPngFile(FFat, path.c_str(), x, y, tw, th, 0, 0, scale, scale);
  }
  if (!ok) {
    Serial.println("Image draw failed");
    drawImageMessage("IMAGE ERROR", "check file");
  } else {
    screenSprite.pushSprite(0, 0);
    Serial.printf("Image %d/%d shown: %dx%d -> %dx%d\n",
                  imageIndex + 1, imageCount, slot.width, slot.height, tw, th);
  }
}

static void updateImage() {
  if (!imageNeedsDraw) return;
  showImageOnce();
}

static void handleImageUpload() {
  HTTPUpload& upload = server.upload();
  if (upload.status == UPLOAD_FILE_START) {
    imageUploadComplete = false;
    imageUploadTooLarge = false;
    imageUploadBytes = 0;
    imageUploadRejected = (imageFreeSlot() < 0);
    if (imageUploadRejected) {
      Serial.printf("Image upload rejected: all %d slots full (%s)\n",
                    IMAGE_MAX_COUNT, upload.filename.c_str());
      return;
    }
    Serial.printf("Image upload start: %s (%u bytes)\n", upload.filename.c_str(), (unsigned)upload.totalSize);
    FFat.remove(IMAGE_TMP_PATH);
    imageUploadFile = FFat.open(IMAGE_TMP_PATH, FILE_WRITE);
    if (!imageUploadFile) {
      imageUploadRejected = true;
      return;
    }
  } else if (upload.status == UPLOAD_FILE_WRITE) {
    if (imageUploadRejected || !imageUploadFile) return;
    if (imageUploadBytes + upload.currentSize > IMAGE_MAX_BYTES) {
      imageUploadTooLarge = true;
      return;
    }
    imageUploadFile.write(upload.buf, upload.currentSize);
    imageUploadBytes += upload.currentSize;
  } else if (upload.status == UPLOAD_FILE_END) {
    if (imageUploadFile) imageUploadFile.close();
    imageUploadComplete = true;
    Serial.printf("Image upload bytes: %u\n", (unsigned)imageUploadBytes);
  } else if (upload.status == UPLOAD_FILE_ABORTED) {
    if (imageUploadFile) imageUploadFile.close();
    if (!imageUploadRejected) FFat.remove(IMAGE_TMP_PATH);
    imageUploadRejected = true;
  }
}

static void handleImageUploadDone() {
  if (imageUploadRejected) {
    server.send(409, "application/json; charset=utf-8",
                "{\"ok\":false,\"error\":\"图片已满 12 张，请先删除\"}");
    return;
  }
  if (imageUploadTooLarge) {
    FFat.remove(IMAGE_TMP_PATH);
    server.send(413, "application/json; charset=utf-8",
                "{\"ok\":false,\"error\":\"图片超过 4MB\"}");
    return;
  }
  if (!imageUploadComplete) {
    FFat.remove(IMAGE_TMP_PATH);
    server.send(400, "application/json; charset=utf-8",
                "{\"ok\":false,\"error\":\"上传未完成\"}");
    return;
  }

  int w = 0, h = 0;
  int fmt = parseImageFile(IMAGE_TMP_PATH, w, h);
  if (!fmt || w <= 0 || h <= 0) {
    FFat.remove(IMAGE_TMP_PATH);
    server.send(400, "application/json; charset=utf-8",
                "{\"ok\":false,\"error\":\"不是有效 JPG/PNG\"}");
    return;
  }
  if (w > IMAGE_MAX_DIM || h > IMAGE_MAX_DIM) {
    FFat.remove(IMAGE_TMP_PATH);
    server.send(422, "application/json; charset=utf-8",
                "{\"ok\":false,\"error\":\"图片尺寸不能超过 2048x2048\"}");
    return;
  }
  int slot = imageFreeSlot();
  if (slot < 0) {
    FFat.remove(IMAGE_TMP_PATH);
    server.send(409, "application/json; charset=utf-8",
                "{\"ok\":false,\"error\":\"图片已满 12 张，请先删除\"}");
    return;
  }
  String path = imagePathOf(slot);
  if (!FFat.rename(IMAGE_TMP_PATH, path.c_str())) {
    FFat.remove(IMAGE_TMP_PATH);
    server.send(500, "application/json; charset=utf-8",
                "{\"ok\":false,\"error\":\"保存失败\"}");
    return;
  }

  imageSlots[slot].exists = true;
  imageSlots[slot].format = (uint8_t)fmt;
  imageSlots[slot].width = w;
  imageSlots[slot].height = h;
  File cf = FFat.open(path, FILE_READ);
  imageSlots[slot].size = cf ? cf.size() : 0;
  if (cf) cf.close();
  ++imageCount;
  if (imageIndex < 0) {
    imageIndex = slot;
    imageNeedsDraw = true;
  }
  Serial.printf("Image uploaded to slot %d: %u bytes, %dx%d fmt=%d (total %d)\n",
                slot, (unsigned)imageSlots[slot].size, w, h, fmt, imageCount);
  server.send(200, "application/json; charset=utf-8", "{\"ok\":true}");
}

static void handleImageDelete() {
  // all=1：清空全部图片；默认删除当前显示的那一张。
  if (server.hasArg("all") && server.arg("all") == "1") {
    for (int i = 0; i < IMAGE_MAX_COUNT; ++i) {
      if (!imageSlots[i].exists) continue;
      FFat.remove(imagePathOf(i));
      imageSlots[i].exists = false;
      imageSlots[i].size = 0;
      imageSlots[i].width = 0;
      imageSlots[i].height = 0;
      imageSlots[i].format = 0;
    }
    imageCount = 0;
    imageIndex = -1;
    Serial.println("All images deleted");
  } else {
    if (imageIndex < 0 || !imageSlots[imageIndex].exists) {
      server.send(404, "application/json; charset=utf-8",
                  "{\"ok\":false,\"error\":\"没有可删除的图片\"}");
      return;
    }
    int slot = imageIndex;
    FFat.remove(imagePathOf(slot));
    imageSlots[slot].exists = false;
    imageSlots[slot].size = 0;
    imageSlots[slot].width = 0;
    imageSlots[slot].height = 0;
    imageSlots[slot].format = 0;
    --imageCount;
    // 自动跳到下一张；没有下一张就退到剩余的任意一张。
    int next = imageNextExisting(slot, 1);
    if (next < 0) next = imageFirstExisting();
    imageIndex = next;
    Serial.printf("Image slot %d deleted, %d left\n", slot, imageCount);
  }
  if (currentMode == MODE_IMAGE) imageNeedsDraw = true;
  server.send(200, "application/json; charset=utf-8", "{\"ok\":true}");
}

// ----------------------------- 手机手写自定义 -----------------------------
static bool parseCustomStrokesFile(const char* path, uint32_t* outSize, uint16_t* outCount, uint16_t* outPoints) {
  File f = FFat.open(path, FILE_READ);
  if (!f) return false;
  uint32_t sz = f.size();
  if (sz < 6 || sz > CUSTOM_STROKES_MAX_BYTES) {
    f.close();
    return false;
  }
  uint8_t head[6];
  if (f.read(head, 6) != 6 || memcmp(head, "CTD1", 4) != 0) {
    f.close();
    return false;
  }
  uint16_t strokes = head[4] | ((uint16_t)head[5] << 8);
  if (strokes == 0 || strokes > CUSTOM_MAX_STROKES) {
    f.close();
    return false;
  }
  uint32_t totalPoints = 0;
  for (uint16_t i = 0; i < strokes; ++i) {
    uint8_t b[2];
    if (f.read(b, 2) != 2) {
      f.close();
      return false;
    }
    uint16_t pc = b[0] | ((uint16_t)b[1] << 8);
    if (totalPoints + pc > CUSTOM_MAX_POINTS) {
      f.close();
      return false;
    }
    totalPoints += pc;
    uint32_t skip = (uint32_t)pc * 2;
    if (f.size() - f.position() < skip) {
      f.close();
      return false;
    }
    if (!f.seek(f.position() + skip)) {
      f.close();
      return false;
    }
  }
  if (f.position() != sz) {
    f.close();
    return false;
  }
  f.close();
  if (outSize) *outSize = sz;
  if (outCount) *outCount = strokes;
  if (outPoints) *outPoints = (uint16_t)totalPoints;
  return true;
}

static void loadCustomInfo() {
  customFileExists = false;
  customFileSize = 0;
  customFormat = 0;
  customWidth = 0;
  customHeight = 0;
  customStrokesExists = false;
  customStrokesSize = 0;
  customStrokesCount = 0;
  customStrokesPoints = 0;
  if (!FFat.exists(CUSTOM_PATH)) {
    if (FFat.exists(CUSTOM_STROKES_PATH)) FFat.remove(CUSTOM_STROKES_PATH);
    return;
  }

  File f = FFat.open(CUSTOM_PATH, FILE_READ);
  if (f) {
    customFileSize = f.size();
    f.close();
  }
  int w = 0, h = 0;
  int fmt = parseImageFile(CUSTOM_PATH, w, h);
  if (fmt && w > 0 && h > 0 && w <= CUSTOM_MAX_DIM && h <= CUSTOM_MAX_DIM) {
    customFormat = (uint8_t)fmt;
    customWidth = w;
    customHeight = h;
    customFileExists = true;
    uint32_t ss = 0;
    uint16_t sc = 0, sp = 0;
    if (parseCustomStrokesFile(CUSTOM_STROKES_PATH, &ss, &sc, &sp) && sp > 0) {
      customStrokesExists = true;
      customStrokesSize = ss;
      customStrokesCount = sc;
      customStrokesPoints = sp;
    } else if (FFat.exists(CUSTOM_STROKES_PATH)) {
      FFat.remove(CUSTOM_STROKES_PATH);
    }
  } else {
    Serial.println("Invalid custom drawing, removing");
    FFat.remove(CUSTOM_PATH);
    if (FFat.exists(CUSTOM_STROKES_PATH)) FFat.remove(CUSTOM_STROKES_PATH);
    customFileSize = 0;
  }
}

static void drawCustomMessage(const char* line1, const char* line2) {
  screenSprite.fillScreen(TFT_BLACK);
  screenSprite.setFont(&fonts::Font2);
  screenSprite.setTextSize(1);
  screenSprite.setTextColor(TFT_CYAN, TFT_BLACK);
  screenSprite.drawCentreString(line1, 120, 98, &fonts::Font2);
  screenSprite.setTextColor(TFT_LIGHTGREY, TFT_BLACK);
  screenSprite.drawCentreString(line2, 120, 124, &fonts::Font2);
  screenSprite.pushSprite(0, 0);
}

static void showCustomOnce() {
  if (!customFileExists) {
    drawCustomMessage("NO DRAWING", "draw in phone");
    return;
  }

  float scale = min(240.0f / customWidth, 240.0f / customHeight);
  int tw = (int)roundf(customWidth * scale);
  int th = (int)roundf(customHeight * scale);
  if (tw < 1) tw = 1;
  if (th < 1) th = 1;
  if (tw > 240) tw = 240;
  if (th > 240) th = 240;
  int x = (240 - tw) / 2;
  int y = (240 - th) / 2;

  screenSprite.fillScreen(TFT_BLACK);
  bool ok = false;
  if (customFormat == 1) {
    ok = screenSprite.drawJpgFile(FFat, CUSTOM_PATH, x, y, tw, th, 0, 0, scale, scale);
  } else if (customFormat == 2) {
    ok = screenSprite.drawPngFile(FFat, CUSTOM_PATH, x, y, tw, th, 0, 0, scale, scale);
  }
  if (!ok) {
    Serial.println("Custom draw failed");
    drawCustomMessage("DRAW ERROR", "check file");
  } else {
    screenSprite.pushSprite(0, 0);
    Serial.printf("Custom shown: %dx%d -> %dx%d\n", customWidth, customHeight, tw, th);
  }
}

static void customReplayClose() {
  if (customReplayFile) customReplayFile.close();
}

static void stopCustomReplay() {
  customReplayClose();
  customReplayState = CUSTOM_REPLAY_IDLE;
  customReplayInStroke = false;
  customReplayHasPrev = false;
}

static void customReplayFallback() {
  customReplayClose();
  customReplayState = CUSTOM_REPLAY_DONE;
  customReplayInStroke = false;
  customReplayHasPrev = false;
  showCustomOnce();
  Serial.println("Custom replay failed, fallback to PNG");
}

static bool openCustomReplayFile() {
  customReplayFile = FFat.open(CUSTOM_STROKES_PATH, FILE_READ);
  if (!customReplayFile) return false;
  uint8_t head[6];
  if (customReplayFile.read(head, 6) != 6 || memcmp(head, "CTD1", 4) != 0) {
    customReplayFile.close();
    return false;
  }
  uint16_t strokes = head[4] | ((uint16_t)head[5] << 8);
  if (strokes == 0 || strokes > CUSTOM_MAX_STROKES) {
    customReplayFile.close();
    return false;
  }
  customReplayStrokeTotal = strokes;
  customReplayStrokeIndex = 0;
  customReplayPointsLeft = 0;
  customReplayInStroke = false;
  customReplayHasPrev = false;
  return true;
}

static void startCustomReplay() {
  stopCustomReplay();
  if (!customFileExists) {
    drawCustomMessage("NO DRAWING", "draw in phone");
    customReplayState = CUSTOM_REPLAY_DONE;
    return;
  }
  if (!customStrokesExists || !openCustomReplayFile()) {
    customReplayState = CUSTOM_REPLAY_DONE;
    showCustomOnce();
    return;
  }

  tft.fillScreen(TFT_BLACK);
  customReplayAt = millis() + CUSTOM_REPLAY_DELAY_MS;
  customReplayNextPointAt = customReplayAt;
  customReplayState = CUSTOM_REPLAY_WAIT;
  Serial.println("Custom replay waiting 1000ms");
}

static void customReplayThickLine(int x0, int y0, int x1, int y1, uint16_t color) {
  int dx = abs(x1 - x0);
  int sx = (x0 < x1) ? 1 : -1;
  int dy = -abs(y1 - y0);
  int sy = (y0 < y1) ? 1 : -1;
  int err = dx + dy;
  for (;;) {
    tft.fillCircle(x0, y0, 3, color);
    if (x0 == x1 && y0 == y1) break;
    int e2 = 2 * err;
    if (e2 >= dy) {
      err += dy;
      x0 += sx;
    }
    if (e2 <= dx) {
      err += dx;
      y0 += sy;
    }
  }
}

static void updateCustom() {
  if (customReplayState == CUSTOM_REPLAY_WAIT) {
    if ((int32_t)(millis() - customReplayAt) < 0) return;
    customReplayState = CUSTOM_REPLAY_PLAY;
    customReplayNextPointAt = millis();
    Serial.println("Custom replay start");
  }
  if (customReplayState != CUSTOM_REPLAY_PLAY) return;

  uint32_t now = millis();
  if ((int32_t)(now - customReplayNextPointAt) < 0) return;

  if (!customReplayInStroke) {
    if (customReplayStrokeIndex >= customReplayStrokeTotal) {
      customReplayClose();
      customReplayState = CUSTOM_REPLAY_DONE;
      Serial.println("Custom replay done");
      return;
    }
    uint8_t b[2];
    if (customReplayFile.read(b, 2) != 2) {
      customReplayFallback();
      return;
    }
    uint16_t pc = b[0] | ((uint16_t)b[1] << 8);
    if (pc > CUSTOM_MAX_POINTS) {
      customReplayFallback();
      return;
    }
    customReplayStrokeIndex++;
    customReplayPointsLeft = pc;
    customReplayInStroke = true;
    customReplayHasPrev = false;
    if (pc == 0) {
      customReplayInStroke = false;
      customReplayNextPointAt = now;
      return;
    }
  }

  uint8_t xy[2];
  if (customReplayFile.read(xy, 2) != 2) {
    customReplayFallback();
    return;
  }
  int x = xy[0];
  int y = xy[1];
  uint16_t color = tft.color565(0xEA, 0xFF, 0xFF);
  if (!customReplayHasPrev) {
    tft.fillCircle(x, y, 3, color);
    customReplayHasPrev = true;
  } else {
    customReplayThickLine(customReplayPrevX, customReplayPrevY, x, y, color);
  }
  customReplayPrevX = x;
  customReplayPrevY = y;
  customReplayPointsLeft--;
  if (customReplayPointsLeft == 0) {
    customReplayInStroke = false;
    customReplayNextPointAt = now + CUSTOM_REPLAY_STROKE_PAUSE_MS;
  } else {
    customReplayNextPointAt = now + CUSTOM_REPLAY_POINT_MS;
  }
}

static void customUploadCloseFiles() {
  if (customPngUploadFile) customPngUploadFile.close();
  if (customStrokesUploadFile) customStrokesUploadFile.close();
}

static void resetCustomUploadSession() {
  customUploadCloseFiles();
  customUploadSessionActive = true;
  customUploadRejected = customFileExists || FFat.exists(CUSTOM_PATH);
  customPngTooLarge = false;
  customStrokesTooLarge = false;
  customPngComplete = false;
  customStrokesComplete = false;
  customPngPresent = false;
  customStrokesPresent = false;
  customPngUploadBytes = 0;
  customStrokesUploadBytes = 0;
  FFat.remove(CUSTOM_TMP_PATH);
  FFat.remove(CUSTOM_STROKES_TMP_PATH);
}

static void customUploadCleanup() {
  customUploadCloseFiles();
  FFat.remove(CUSTOM_TMP_PATH);
  FFat.remove(CUSTOM_STROKES_TMP_PATH);
  customUploadSessionActive = false;
}

static void handleCustomUpload() {
  HTTPUpload& upload = server.upload();
  if (upload.status == UPLOAD_FILE_START) {
    if (!customUploadSessionActive) resetCustomUploadSession();
    if (customUploadRejected) {
      Serial.printf("Custom upload rejected: already exists (%s)\n", upload.filename.c_str());
      return;
    }
    if (upload.name == "file") {
      customPngPresent = true;
      FFat.remove(CUSTOM_TMP_PATH);
      customPngUploadFile = FFat.open(CUSTOM_TMP_PATH, FILE_WRITE);
      if (!customPngUploadFile) customUploadRejected = true;
    } else if (upload.name == "strokes") {
      customStrokesPresent = true;
      FFat.remove(CUSTOM_STROKES_TMP_PATH);
      customStrokesUploadFile = FFat.open(CUSTOM_STROKES_TMP_PATH, FILE_WRITE);
      if (!customStrokesUploadFile) customUploadRejected = true;
    }
  } else if (upload.status == UPLOAD_FILE_WRITE) {
    if (customUploadRejected) return;
    if (upload.name == "file") {
      if (!customPngUploadFile) return;
      if (customPngUploadBytes + upload.currentSize > CUSTOM_MAX_BYTES) {
        customPngTooLarge = true;
        customPngUploadFile.close();
        return;
      }
      customPngUploadFile.write(upload.buf, upload.currentSize);
      customPngUploadBytes += upload.currentSize;
    } else if (upload.name == "strokes") {
      if (!customStrokesUploadFile) return;
      if (customStrokesUploadBytes + upload.currentSize > CUSTOM_STROKES_MAX_BYTES) {
        customStrokesTooLarge = true;
        customStrokesUploadFile.close();
        return;
      }
      customStrokesUploadFile.write(upload.buf, upload.currentSize);
      customStrokesUploadBytes += upload.currentSize;
    }
  } else if (upload.status == UPLOAD_FILE_END) {
    if (upload.name == "file") {
      if (customPngUploadFile) customPngUploadFile.close();
      customPngComplete = true;
      Serial.printf("Custom PNG bytes: %u\n", (unsigned)customPngUploadBytes);
    } else if (upload.name == "strokes") {
      if (customStrokesUploadFile) customStrokesUploadFile.close();
      customStrokesComplete = true;
      Serial.printf("Custom strokes bytes: %u\n", (unsigned)customStrokesUploadBytes);
    }
  } else if (upload.status == UPLOAD_FILE_ABORTED) {
    customUploadCloseFiles();
    customUploadRejected = true;
    customUploadSessionActive = false;
  }
}

static void handleCustomUploadDone() {
  if (customUploadRejected) {
    customUploadCleanup();
    server.send(409, "application/json; charset=utf-8",
                "{\"ok\":false,\"error\":\"已有一张自定义画面，请先清空\"}");
    return;
  }
  if (!customPngPresent || !customPngComplete) {
    customUploadCleanup();
    server.send(400, "application/json; charset=utf-8",
                "{\"ok\":false,\"error\":\"上传未完成\"}");
    return;
  }
  if (customPngTooLarge) {
    customUploadCleanup();
    server.send(413, "application/json; charset=utf-8",
                "{\"ok\":false,\"error\":\"自定义图片超过 4MB\"}");
    return;
  }
  if (customStrokesPresent && (!customStrokesComplete || customStrokesTooLarge)) {
    customUploadCleanup();
    server.send(400, "application/json; charset=utf-8",
                "{\"ok\":false,\"error\":\"笔画数据上传失败\"}");
    return;
  }

  int w = 0, h = 0;
  int fmt = parseImageFile(CUSTOM_TMP_PATH, w, h);
  if (!fmt || w <= 0 || h <= 0) {
    customUploadCleanup();
    server.send(400, "application/json; charset=utf-8",
                "{\"ok\":false,\"error\":\"不是有效图片\"}");
    return;
  }
  if (w > CUSTOM_MAX_DIM || h > CUSTOM_MAX_DIM) {
    customUploadCleanup();
    server.send(422, "application/json; charset=utf-8",
                "{\"ok\":false,\"error\":\"自定义图片尺寸超限\"}");
    return;
  }

  bool strokesValid = false;
  uint32_t strokesSize = 0;
  uint16_t strokesCount = 0, strokesPoints = 0;
  if (customStrokesPresent) {
    if (!parseCustomStrokesFile(CUSTOM_STROKES_TMP_PATH, &strokesSize, &strokesCount, &strokesPoints) ||
        strokesPoints == 0) {
      customUploadCleanup();
      server.send(422, "application/json; charset=utf-8",
                  "{\"ok\":false,\"error\":\"笔画数据无效\"}");
      return;
    }
    strokesValid = true;
  }

  if (customFileExists || FFat.exists(CUSTOM_PATH)) {
    customUploadCleanup();
    server.send(409, "application/json; charset=utf-8",
                "{\"ok\":false,\"error\":\"已有一张自定义画面，请先清空\"}");
    return;
  }
  if (!FFat.rename(CUSTOM_TMP_PATH, CUSTOM_PATH)) {
    customUploadCleanup();
    server.send(500, "application/json; charset=utf-8",
                "{\"ok\":false,\"error\":\"保存失败\"}");
    return;
  }
  if (strokesValid) {
    if (!FFat.rename(CUSTOM_STROKES_TMP_PATH, CUSTOM_STROKES_PATH)) {
      FFat.remove(CUSTOM_PATH);
      customUploadCleanup();
      server.send(500, "application/json; charset=utf-8",
                  "{\"ok\":false,\"error\":\"保存笔画失败\"}");
      return;
    }
  } else if (FFat.exists(CUSTOM_STROKES_PATH)) {
    FFat.remove(CUSTOM_STROKES_PATH);
  }

  customFileExists = true;
  customFormat = (uint8_t)fmt;
  customWidth = w;
  customHeight = h;
  File cf = FFat.open(CUSTOM_PATH, FILE_READ);
  customFileSize = cf ? cf.size() : 0;
  if (cf) cf.close();
  customStrokesExists = strokesValid;
  customStrokesSize = strokesValid ? strokesSize : 0;
  customStrokesCount = strokesValid ? strokesCount : 0;
  customStrokesPoints = strokesValid ? strokesPoints : 0;
  customUploadCleanup();
  if (currentMode == MODE_CUSTOM) startCustomReplay();
  Serial.printf("Custom uploaded: %u bytes, %dx%d fmt=%d, strokes=%s size=%u points=%u\n",
                (unsigned)customFileSize, customWidth, customHeight, customFormat,
                strokesValid ? "yes" : "no", (unsigned)customStrokesSize,
                (unsigned)customStrokesPoints);
  server.send(200, "application/json; charset=utf-8", "{\"ok\":true}");
}

static void handleCustomDelete() {
  stopCustomReplay();
  if (FFat.exists(CUSTOM_PATH)) FFat.remove(CUSTOM_PATH);
  if (FFat.exists(CUSTOM_STROKES_PATH)) FFat.remove(CUSTOM_STROKES_PATH);
  customFileExists = false;
  customFileSize = 0;
  customFormat = 0;
  customWidth = 0;
  customHeight = 0;
  customStrokesExists = false;
  customStrokesSize = 0;
  customStrokesCount = 0;
  customStrokesPoints = 0;
  if (currentMode == MODE_CUSTOM) {
    drawCustomMessage("NO DRAWING", "draw in phone");
    customReplayState = CUSTOM_REPLAY_DONE;
  }
  server.send(200, "application/json; charset=utf-8", "{\"ok\":true}");
}

// ----------------------------- 网页预览 -----------------------------
static void sendPreviewFrame(WebServer &srv, uint16_t *buf) {
  if (!frame || !buf) {
    srv.send(503, "application/json", "{\"error\":\"preview unavailable\"}");
    return;
  }
  // screenSprite 写入的帧是 big-endian RGB565；fish / fireworks / GIF 是 little-endian。
  // 预览统一转成 little-endian，页面按 RGB565 解码。
  bool bigEndian = (currentMode == MODE_CLOCK || currentMode == MODE_IMAGE ||
                    currentMode == MODE_FIREWORKS || currentMode == MODE_CUSTOM ||
                    (currentMode == MODE_GIF && !gifOpen));
  const int pw = 120;
  const int sampleStep = 240 / pw;
  for (int y = 0; y < pw; ++y) {
    const uint16_t* src = frame + (y * sampleStep) * 240;
    uint16_t* dst = buf + y * pw;
    if (bigEndian) {
      for (int x = 0; x < pw; ++x) {
        uint16_t v = src[x * sampleStep];
        dst[x] = (uint16_t)((v >> 8) | (v << 8));
      }
    } else {
      for (int x = 0; x < pw; ++x) dst[x] = src[x * sampleStep];
    }
  }
  srv.sendHeader("Cache-Control", "no-store");
  srv.sendHeader("Access-Control-Allow-Origin", "*");
  srv.sendHeader("Access-Control-Expose-Headers", "X-Preview-Size");
  srv.sendHeader("X-Preview-Size", String(pw));
  const int len = pw * pw * 2;
  srv.setContentLength(len);
  srv.send(200, "application/octet-stream", "");
  // Send the preview in small chunks so the preview task can yield between
  // writes. This keeps the main display loop from stalling for a whole frame.
  for (int off = 0; off < len; off += 2048) {
    int n = (len - off < 2048) ? (len - off) : 2048;
    srv.sendContent((const char*)buf + off, n);
    vTaskDelay(1);
  }
}

static void handleFramePreview() {
  // Older page caches may still call the main port. Hand them off to the
  // dedicated preview task instead of blocking the display loop.
  IPAddress ip = (WiFi.status() == WL_CONNECTED) ? WiFi.localIP() : WiFi.softAPIP();
  String target = "http://" + ip.toString() + ":81/frame";
  server.sendHeader("Cache-Control", "no-store");
  server.sendHeader("Access-Control-Allow-Origin", "*");
  server.sendHeader("Location", target);
  server.send(302, "text/plain", "");
}

static void handlePreviewFrame81() {
  sendPreviewFrame(previewServer, previewBuffer2);
}

static void previewTask(void *param) {
  (void)param;
  previewServer.on("/frame", HTTP_GET, handlePreviewFrame81);
  previewServer.begin();
  for (;;) {
    previewServer.handleClient();
    vTaskDelay(1);
  }
}

static void startPreviewTask() {
  if (previewTaskStarted) return;
  previewTaskStarted = true;
  xTaskCreatePinnedToCore(previewTask, "preview81", 8192, nullptr, 0, nullptr, 0);
}

// ----------------------------- 网络 -----------------------------
static void handleRoot() {
  server.sendHeader("Cache-Control", "no-store, no-cache, must-revalidate");
  if (WiFi.status() == WL_CONNECTED) {
    server.send_P(200, "text/html; charset=utf-8", INDEX_HTML);
  } else {
    server.send_P(200, "text/html; charset=utf-8", WIFI_HTML);
  }
}

static void handleWifiScan() {
  int n = WiFi.scanNetworks(false, false, false, 300);
  StaticJsonDocument<4096> doc;
  JsonArray list = doc.createNestedArray("networks");
  for (int i = 0; i < n; ++i) {
    String ssid = WiFi.SSID(i);
    if (ssid.length() == 0) continue;
    bool duplicate = false;
    for (JsonObject o : list) {
      if (o["ssid"].as<String>() == ssid) {
        duplicate = true;
        break;
      }
    }
    if (duplicate) continue;
    JsonObject o = list.createNestedObject();
    o["ssid"] = ssid;
    o["rssi"] = WiFi.RSSI(i);
    o["secure"] = WiFi.encryptionType(i) != WIFI_AUTH_OPEN;
  }
  WiFi.scanDelete();
  String out;
  serializeJson(doc, out);
  server.send(200, "application/json; charset=utf-8", out);
}

static void handleWifiSave() {
  String ssid = server.arg("ssid");
  String pass = server.arg("pass");
  ssid.trim();
  if (ssid.length() == 0 || ssid.length() > 32) {
    server.send(400, "application/json; charset=utf-8",
                "{\"ok\":false,\"error\":\"WiFi 名称不能为空，且最多 32 个字符\"}");
    return;
  }
  if (pass.length() > 64) {
    server.send(400, "application/json; charset=utf-8",
                "{\"ok\":false,\"error\":\"WiFi 密码最多 64 个字符\"}");
    return;
  }
  prefs.putString("wifiSsid", ssid);
  prefs.putString("wifiPass", pass);
  prefs.putBool("forceSetup", false);
  Serial.printf("WiFi credentials saved: %s\n", ssid.c_str());
  server.send(200, "application/json; charset=utf-8", "{\"ok\":true}");
  wifiRebootAt = millis() + 1200;
}

static void handleWifiReset() {
  prefs.remove("wifiSsid");
  prefs.remove("wifiPass");
  prefs.putBool("forceSetup", true);
  server.send(200, "application/json; charset=utf-8", "{\"ok\":true}");
  wifiRebootAt = millis() + 1200;
}

static void handleStatus() {
  // 预留 8 个地址名（每个最多 ~48 字节转义后）的空间
  char buf[1100];
  int curImageSize = (imageIndex >= 0 && imageSlots[imageIndex].exists)
                         ? (int)imageSlots[imageIndex].size : 0;
  int n = snprintf(buf, sizeof(buf),
           "{\"mode\":\"%s\",\"modeId\":%d,\"ip\":\"%s\",\"uptime\":%lu,\"heap\":%u,"
           "\"locName\":\"%s\",\"gifExists\":%s,\"gifSize\":%u,"
           "\"imageExists\":%s,\"imageSize\":%u,\"imageCount\":%d,\"imageIndex\":%d,"
           "\"locCount\":%d,\"locIndex\":%d,\"locRotate\":%s,\"locNames\":[",
           modeName(currentMode), currentMode,
           WiFi.localIP().toString().c_str(),
           (unsigned long)((millis() - bootMs) / 1000),
           (unsigned)ESP.getFreeHeap(),
           locationName.c_str(),
           gifFileExists ? "true" : "false",
           (unsigned)gifFileSize,
           imageCount > 0 ? "true" : "false",
           (unsigned)curImageSize,
           imageCount,
           imageIndex + 1,
           savedLocationCount,
           savedLocationIndex + 1,
           locationAutoRotate ? "true" : "false");
  for (int i = 0; i < savedLocationCount && n < (int)sizeof(buf) - 80; ++i) {
    n += snprintf(buf + n, sizeof(buf) - n, "%s\"%s\"",
                  i ? "," : "", savedLocations[i].name);
  }
  n += snprintf(buf + n, sizeof(buf) - n,
           "],\"customExists\":%s,\"customSize\":%u,"
           "\"customStrokes\":%s,\"customStrokesSize\":%u,"
           "\"customStrokesCount\":%u,\"customStrokesPoints\":%u,"
           "\"rotation\":%u,\"mirror\":%s}",
           customFileExists ? "true" : "false",
           (unsigned)customFileSize,
           customStrokesExists ? "true" : "false",
           (unsigned)customStrokesSize,
           (unsigned)customStrokesCount,
           (unsigned)customStrokesPoints,
           (unsigned)displayRotation,
           displayMirror ? "true" : "false");
  (void)n;
  server.send(200, "application/json; charset=utf-8", buf);
}

static void composeFishFrame() {
  tide::render(2, cyclePos);
  for (int i = 0; i < 240 * 240; ++i) {
    frame[i] = tide::colors[tide::light[i]];
  }
  tide::drawSmoothFish(frame);
  tide::drawFrontAnemones(frame, cyclePos);
  tide::drawFood(frame);
  tft.pushImage(0, 0, 240, 240, frame);
}

static void handleFeed() {
  int n = tide::feedFood();
  // Compose and push before answering the HTTP request.  The new grains are
  // already inside the visible tank and are on the topmost layer, so the
  // display does not depend on the next loop tick or on preview traffic.
  if (currentMode == MODE_FISH) {
    composeFishFrame();
    lastFrame = millis();
  }
  char buf[48];
  snprintf(buf, sizeof(buf), "{\"fed\":%d}", n);
  server.send(200, "application/json; charset=utf-8", buf);
}

static void setMode(int m) {
  if (m != MODE_FISH && m != MODE_CLOCK && m != MODE_FIREWORKS && m != MODE_GIF && m != MODE_IMAGE &&
      m != MODE_CUSTOM && m != MODE_SHARK && m != MODE_JELLY && m != MODE_MANTA && m != MODE_TURTLE) return;
  if (m != MODE_GIF) stopGif();
  bool leavingCustom = (currentMode == MODE_CUSTOM && m != MODE_CUSTOM);
  if (leavingCustom) stopCustomReplay();
  currentMode = m;
  if (m == MODE_FISH || m == MODE_SHARK || m == MODE_JELLY || m == MODE_MANTA || m == MODE_TURTLE)
    lastFrame = millis();
  if (m == MODE_CLOCK) lastClockDraw = 0;
  if (m == MODE_FIREWORKS) initFireworks();
  if (m == MODE_GIF) {
    gifMsgState = 0;
    gifNextFrameAt = 0;
  }
  if (m == MODE_IMAGE) imageNeedsDraw = true;
  if (m == MODE_CUSTOM) startCustomReplay();
}

// 独立任务轮询 BOOT，避免 GIF/图片等模式阻塞 loop 时漏掉短按
static void bootButtonTask(void* parameter) {
  bool raw = (digitalRead(BOOT_BUTTON_PIN) == HIGH);
  bool stable = raw;
  uint32_t rawAt = millis();
  bool pending = false;
  bool secondPress = false;
  uint32_t pendingAt = 0;

  for (;;) {
    uint32_t now = millis();
    bool r = (digitalRead(BOOT_BUTTON_PIN) == HIGH);
    if (r != raw) {
      raw = r;
      rawAt = now;
    }
    if (now - rawAt >= BOOT_DEBOUNCE_MS && r != stable) {
      stable = r;
      if (stable == LOW) {
        if (pending && (now - pendingAt <= BOOT_DOUBLE_CLICK_MS)) {
          pending = false;
          secondPress = true;
        }
      } else {
        if (secondPress) {
          secondPress = false;
          bootFeedRequested = true;
        } else {
          pending = true;
          pendingAt = now;
        }
      }
    }
    if (pending && now - pendingAt > BOOT_DOUBLE_CLICK_MS && stable == HIGH) {
      pending = false;
      bootNextModeRequested = true;
    }
    vTaskDelay(pdMS_TO_TICKS(5));
  }
}

// BOOT 循环顺序：鱼缸→鲨鱼→水母→海龟→蝠鲼→时间天气→烟花→GIF→图片→自定义
static void advanceBootMode() {
  static const int kBootCycle[] = {
      MODE_FISH, MODE_SHARK, MODE_JELLY, MODE_TURTLE, MODE_MANTA,
      MODE_CLOCK, MODE_FIREWORKS, MODE_GIF, MODE_IMAGE, MODE_CUSTOM};
  int idx = 0;
  for (int i = 0; i < 10; ++i) {
    if (kBootCycle[i] == currentMode) { idx = i; break; }
  }
  setMode(kBootCycle[(idx + 1) % 10]);
  Serial.printf("BOOT: mode %d\n", currentMode);
}

static void handleBootCommands() {
  if (bootNextModeRequested) {
    bootNextModeRequested = false;
    // 图片模式下单击 = 显示下一张（多于一张时）；只有一张或没有图片时仍是切换模式。
    if (currentMode == MODE_IMAGE && imageCount > 1) {
      int next = imageNextExisting(imageIndex, 1);
      if (next >= 0 && next != imageIndex) {
        imageIndex = next;
        imageNeedsDraw = true;
        Serial.printf("BOOT single: image %d/%d\n", imageIndex + 1, imageCount);
        return;
      }
    }
    advanceBootMode();
  }
  if (bootFeedRequested) {
    bootFeedRequested = false;
    if (currentMode == MODE_FISH) {
      int n = tide::feedFood();
      composeFishFrame();
      lastFrame = millis();
      Serial.printf("BOOT double-click: feed %d\n", n);
    } else if (currentMode == MODE_CLOCK && savedLocationCount > 1) {
      // 时钟模式下双击 = 切换下一个地址的天气（多于一个地址时）。
      nextLocation();
    } else if (currentMode == MODE_IMAGE) {
      // 图片模式单击已被占用，双击 = 切到下一个模式。
      advanceBootMode();
    } else {
      Serial.println("BOOT double-click ignored (no action in this mode)");
    }
  }
}

static void handleMode() {
  if (!server.hasArg("m")) {
    server.send(400, "application/json", "{\"error\":\"missing m\"}");
    return;
  }
  int m = server.arg("m").toInt();
  if (m != MODE_FISH && m != MODE_CLOCK && m != MODE_FIREWORKS && m != MODE_GIF && m != MODE_IMAGE &&
      m != MODE_CUSTOM && m != MODE_SHARK && m != MODE_JELLY && m != MODE_MANTA && m != MODE_TURTLE) {
    server.send(400, "application/json", "{\"error\":\"bad mode\"}");
    return;
  }
  setMode(m);
  char buf[96];
  snprintf(buf, sizeof(buf), "{\"mode\":\"%s\"}", modeName(m));
  server.send(200, "application/json; charset=utf-8", buf);
}

static void handleRotation() {
  if (!server.hasArg("r") && !server.hasArg("m")) {
    server.send(400, "application/json; charset=utf-8",
                "{\"ok\":false,\"error\":\"missing r/m\"}");
    return;
  }
  if (server.hasArg("r")) {
    int r = server.arg("r").toInt();
    if (r < 0 || r > 3) {
      server.send(400, "application/json; charset=utf-8",
                  "{\"ok\":false,\"error\":\"bad rotation\"}");
      return;
    }
    displayRotation = (uint8_t)r;
    prefs.putUChar("screenRot", displayRotation);
  }
  if (server.hasArg("m")) {
    int m = server.arg("m").toInt();
    if (m < 0 || m > 1) {
      server.send(400, "application/json; charset=utf-8",
                  "{\"ok\":false,\"error\":\"bad mirror\"}");
      return;
    }
    displayMirror = (m != 0);
    prefs.putBool("screenMirror", displayMirror);
  }
  tft.setRotation((displayRotation + (displayMirror ? 4 : 0)) & 7);
  tft.fillScreen(TFT_BLACK);
  setMode(currentMode);
  Serial.printf("Display orientation: rotation=%u mirror=%s\n",
                displayRotation, displayMirror ? "yes" : "no");
  char buf[96];
  snprintf(buf, sizeof(buf), "{\"ok\":true,\"rotation\":%u,\"mirror\":%s}",
           displayRotation, displayMirror ? "true" : "false");
  server.send(200, "application/json; charset=utf-8", buf);
}

static void handleLocation() {
  char buf[256];
  if (server.hasArg("mode") && server.arg("mode") == "auto") {
    if (!locateByIP()) {
      server.send(500, "application/json; charset=utf-8",
                  "{\"ok\":false,\"error\":\"IP location failed\"}");
      return;
    }
    snprintf(buf, sizeof(buf), "{\"ok\":true,\"name\":\"%s\",\"label\":\"%s\"}",
             locationName.c_str(), locationLabel.c_str());
    server.send(200, "application/json; charset=utf-8", buf);
    return;
  }
  server.send(400, "application/json; charset=utf-8",
              "{\"ok\":false,\"error\":\"missing mode\"}");
}

// 天气模拟：把当前天气代码临时替换为指定值，立即在时间天气界面生效。
// 15 分钟后（天气常规刷新周期）自动被真实数据覆盖；code=-1 立即恢复真实天气。
static void handleWeatherSim() {
  if (!server.hasArg("code")) {
    server.send(400, "application/json; charset=utf-8",
                "{\"ok\":false,\"error\":\"missing code\"}");
    return;
  }
  int code = server.arg("code").toInt();
  if (code == -1) {
    weatherValid = false;
    lastWeatherOk = 0;
    lastWeatherAttempt = 0;
    Serial.println("Weather sim cleared, refetching real weather");
  } else {
    weatherCode = code;
    weatherValid = true;
    lastWeatherOk = millis();      // 视为刚刷新，15 分钟内不被覆盖
    lastWeatherAttempt = millis();  // 同时挡住 60 秒内的自动重取
    Serial.printf("Weather sim: code=%d\n", code);
  }
  if (currentMode == MODE_CLOCK) lastClockDraw = 0;
  char buf[96];
  snprintf(buf, sizeof(buf), "{\"ok\":true,\"code\":%d}", code);
  server.send(200, "application/json; charset=utf-8", buf);
}

// URL 编码（中文地名查询需要）
static String urlEncode(const String& s) {
  const char* hex = "0123456789ABCDEF";
  String out;
  out.reserve(s.length() * 3);
  for (unsigned i = 0; i < s.length(); ++i) {
    char c = s[i];
    if (isalnum((unsigned char)c) || c == '-' || c == '_' || c == '.' || c == '~') {
      out += c;
    } else {
      out += '%';
      out += hex[(c >> 4) & 0xF];
      out += hex[c & 0xF];
    }
  }
  return out;
}

// 地名以某个 UTF-8 后缀结尾？市/区/县/旗/镇/乡/州/盟/街道 都是 3 字节。
static bool endsWithSuffix(const String& s, const char* suffix) {
  int sl = strlen(suffix);
  return (int)s.length() >= sl && s.endsWith(suffix);
}

// 去掉末尾一级行政后缀（市/区/县/旗/镇/乡），返回去掉后的名字，没匹配返回空串。
static String stripAdminSuffix(const String& s) {
  static const char* suffixes[] = {"市", "区", "县", "旗", "镇", "乡"};
  for (const char* suf : suffixes) {
    if (endsWithSuffix(s, suf)) return s.substring(0, s.length() - strlen(suf));
  }
  return String();
}

// 向 geocoding API 查询一个候选名。返回 1=命中（出参已填），0=无结果，-1=网络/解析失败。
static int geoQuery(const String& q, float& lat, float& lon, String& display) {
  WiFiClientSecure client;
  client.setInsecure();
  HTTPClient http;
  http.setTimeout(8000);
  String url = "https://geocoding-api.open-meteo.com/v1/search?count=1&language=zh&name=" +
               urlEncode(q);
  if (!http.begin(client, url)) return -1;
  int code = http.GET();
  if (code != HTTP_CODE_OK) { http.end(); return -1; }
  String payload = http.getString();
  http.end();

  DynamicJsonDocument doc(2048);
  if (deserializeJson(doc, payload)) return -1;
  JsonArray results = doc["results"];
  if (results.isNull() || results.size() == 0) return 0;

  JsonObject hit = results[0];
  float la = hit["latitude"] | 0.0f;
  float lo = hit["longitude"] | 0.0f;
  if (la == 0.0f && lo == 0.0f) return 0;
  String name = hit["name"] | "";
  String admin1 = hit["admin1"] | "";
  String disp = name;
  if (admin1.length() && admin1 != name) disp += " " + admin1;
  lat = la;
  lon = lo;
  display = disp;
  return 1;
}

// 手动地点搜索：代理 Open-Meteo geocoding API。该 API 的中文地名库不带
// “市/区/县”后缀（“郑州”能查到，“郑州市/管城区”查不到），所以依次尝试：
// 原文 → 去掉末尾行政后缀 → “北京市海淀区”这类复合名取“市”后面的部分。
static void handleLocationSearch() {
  if (!server.hasArg("q")) {
    server.send(400, "application/json; charset=utf-8",
                "{\"ok\":false,\"error\":\"missing q\"}");
    return;
  }
  String q = server.arg("q");
  q.trim();
  if (q.length() == 0 || q.length() > 32) {
    server.send(400, "application/json; charset=utf-8",
                "{\"ok\":false,\"error\":\"地名不能为空\"}");
    return;
  }

  // 生成候选列表（最多 4 个，去重）
  String candidates[4];
  int nCand = 0;
  candidates[nCand++] = q;
  String stripped = stripAdminSuffix(q);
  if (stripped.length() && stripped != q) candidates[nCand++] = stripped;
  int cityPos = q.lastIndexOf("市");  // “北京市海淀区” → “海淀区”
  if (cityPos >= 0) {
    String tail = q.substring(cityPos + 3);
    if (tail.length()) {
      if (tail != q) candidates[nCand++] = tail;
      String tailStripped = stripAdminSuffix(tail);
      if (tailStripped.length() && tailStripped != tail) candidates[nCand++] = tailStripped;
    }
  }
  if (nCand > 4) nCand = 4;

  float lat = 0, lon = 0;
  String display;
  int found = 0;
  for (int i = 0; i < nCand; ++i) {
    int r = geoQuery(candidates[i], lat, lon, display);
    if (r == 1) { found = 1; break; }
    if (r < 0) {  // 网络层失败，继续试下一个候选意义不大，但多试一次也无妨
      found = -1;
      continue;
    }
  }
  if (found != 1) {
    if (found < 0) {
      server.send(502, "application/json; charset=utf-8",
                  "{\"ok\":false,\"error\":\"搜索服务不可用\"}");
    } else {
      server.send(404, "application/json; charset=utf-8",
                  "{\"ok\":false,\"error\":\"未找到该地点，试试只输入核心名（如：海淀）\"}");
    }
    return;
  }

  // display 已在 geoQuery 中拼好（区县 + 上级地名）。
  // 同名地址去重：已存在就切过去，不存在就加入列表尾部。
  int existing = -1;
  for (int i = 0; i < savedLocationCount; ++i) {
    if (savedLocations[i].lat == lat && savedLocations[i].lon == lon) { existing = i; break; }
  }
  if (existing >= 0) {
    selectLocation(existing);
  } else {
    if (savedLocationCount >= LOCATION_MAX) {
      server.send(409, "application/json; charset=utf-8",
                  "{\"ok\":false,\"error\":\"地址已满 8 个，请先删除\"}");
      return;
    }
    strncpy(savedLocations[savedLocationCount].name, display.c_str(), 47);
    savedLocations[savedLocationCount].name[47] = 0;
    savedLocations[savedLocationCount].lat = lat;
    savedLocations[savedLocationCount].lon = lon;
    ++savedLocationCount;
    saveSavedLocations();
    selectLocation(savedLocationCount - 1);
    // 单地址列表里保存的第一个地址也写入旧的当前定位字段，兼容老逻辑
    saveLocation();
  }
  Serial.printf("Manual location: %s (%.2f, %.2f) [%d/%d]\n",
                locationName.c_str(), lat, lon, savedLocationIndex + 1, savedLocationCount);

  char buf[192];
  snprintf(buf, sizeof(buf),
           "{\"ok\":true,\"name\":\"%s\",\"lat\":%.4f,\"lon\":%.4f,\"count\":%d}",
           locationName.c_str(), lat, lon, savedLocationCount);
  server.send(200, "application/json; charset=utf-8", buf);
}

// 地址列表管理：删除 ?idx=、清空 ?all=1、轮播开关 ?rotate=0/1、切换 ?select=
static void handleLocationList() {
  if (server.hasArg("select")) {
    int idx = server.arg("select").toInt();
    if (idx < 0 || idx >= savedLocationCount) {
      server.send(400, "application/json; charset=utf-8",
                  "{\"ok\":false,\"error\":\"地址序号无效\"}");
      return;
    }
    selectLocation(idx);
  } else if (server.hasArg("delete")) {
    int idx = server.arg("delete").toInt();
    if (idx < 0 || idx >= savedLocationCount) {
      server.send(400, "application/json; charset=utf-8",
                  "{\"ok\":false,\"error\":\"地址序号无效\"}");
      return;
    }
    for (int i = idx; i < savedLocationCount - 1; ++i) savedLocations[i] = savedLocations[i + 1];
    --savedLocationCount;
    if (savedLocationIndex >= savedLocationCount) savedLocationIndex = 0;
    saveSavedLocations();
    if (savedLocationCount > 0) selectLocation(savedLocationIndex);
    Serial.printf("Location %d deleted, %d left\n", idx, savedLocationCount);
  } else if (server.hasArg("all") && server.arg("all") == "1") {
    savedLocationCount = 0;
    savedLocationIndex = 0;
    saveSavedLocations();
    Serial.println("Location list cleared");
  } else if (server.hasArg("rotate")) {
    locationAutoRotate = (server.arg("rotate") == "1");
    prefs.putBool("locRotate", locationAutoRotate);
    locationRotateAt = millis() + LOCATION_AUTO_ROTATE_MS;
    Serial.printf("Location auto rotate: %s\n", locationAutoRotate ? "on" : "off");
  } else {
    server.send(400, "application/json; charset=utf-8",
                "{\"ok\":false,\"error\":\"缺少参数\"}");
    return;
  }
  server.send(200, "application/json; charset=utf-8", "{\"ok\":true}");
}

static void startWeb() {
  if (webStarted) return;
  webStarted = true;

  server.on("/", HTTP_GET, handleRoot);
  server.on("/api/status", HTTP_GET, handleStatus);
  server.on("/api/feed", HTTP_POST, handleFeed);
  server.on("/api/mode", HTTP_GET, handleMode);
  server.on("/api/rotation", HTTP_GET, handleRotation);
  server.on("/api/location", HTTP_GET, handleLocation);
  server.on("/api/location/search", HTTP_GET, handleLocationSearch);
  server.on("/api/location/list", HTTP_GET, handleLocationList);
  server.on("/api/weather/sim", HTTP_GET, handleWeatherSim);
  server.on("/api/gif/upload", HTTP_POST, handleGifUploadDone, handleGifUpload);
  server.on("/api/gif/delete", HTTP_POST, handleGifDelete);
  server.on("/api/image/upload", HTTP_POST, handleImageUploadDone, handleImageUpload);
  server.on("/api/image/delete", HTTP_POST, handleImageDelete);
  server.on("/api/custom/upload", HTTP_POST, handleCustomUploadDone, handleCustomUpload);
  server.on("/api/custom/delete", HTTP_POST, handleCustomDelete);
  server.on("/api/custom/file", HTTP_GET, []() {
    if (!customFileExists || !FFat.exists(CUSTOM_PATH)) {
      server.send(404, "application/json", "{\"error\":\"no custom drawing\"}");
      return;
    }
    File f = FFat.open(CUSTOM_PATH, FILE_READ);
    if (!f) {
      server.send(500, "application/json", "{\"error\":\"open failed\"}");
      return;
    }
    server.sendHeader("Cache-Control", "no-store");
    server.streamFile(f, customFormat == 1 ? "image/jpeg" : "image/png");
    f.close();
  });
  server.on("/api/custom/strokes", HTTP_GET, []() {
    if (!customStrokesExists || !FFat.exists(CUSTOM_STROKES_PATH)) {
      server.send(404, "application/json", "{\"error\":\"no strokes\"}");
      return;
    }
    File f = FFat.open(CUSTOM_STROKES_PATH, FILE_READ);
    if (!f) {
      server.send(500, "application/json", "{\"error\":\"open failed\"}");
      return;
    }
    server.sendHeader("Cache-Control", "no-store");
    server.streamFile(f, "application/octet-stream");
    f.close();
  });
  server.on("/api/frame", HTTP_GET, handleFramePreview);
  server.on("/api/wifi/scan", HTTP_GET, handleWifiScan);
  server.on("/api/wifi/save", HTTP_POST, handleWifiSave);
  server.on("/api/wifi/reset", HTTP_POST, handleWifiReset);
  server.on("/favicon.ico", HTTP_GET, []() { server.send(204); });
  server.onNotFound([]() {
    if (WiFi.status() != WL_CONNECTED) {
      server.sendHeader("Location", "http://192.168.4.1/");
      server.send(302, "text/plain", "WiFi setup");
    } else {
      server.send(404, "text/plain", "Not found");
    }
  });
  server.begin();
  startPreviewTask();
}

static void startStaServices() {
  if (staServicesStarted) return;
  staServicesStarted = true;
  if (!timeConfigured) {
    configTzTime("CST-8", "ntp.aliyun.com", "ntp.tencent.com", "pool.ntp.org");
    timeConfigured = true;
  }
  if (MDNS.begin("cybertank")) {
    MDNS.addService("http", "tcp", 80);
  }
  Serial.print("HTTP ready: http://");
  Serial.println(WiFi.localIP());
  // IP 不再整页显示（那会盖住正在播放的鱼缸并阻塞 4 秒），
  // 需要看 IP 时查串口输出或直接访问 cybertank.local。
}

static void showSetupInfo() {
  tft.fillScreen(TFT_BLACK);
  tft.setFont(&fonts::Font2);
  tft.setTextSize(1);
  tft.setTextColor(TFT_CYAN, TFT_BLACK);
  tft.drawCentreString("WIFI SETUP", 120, 38, &fonts::Font2);
  tft.setTextColor(TFT_WHITE, TFT_BLACK);
  String apLine = String("AP: ") + AP_SSID;
  tft.drawCentreString(apLine.c_str(), 120, 82, &fonts::Font2);
  tft.setTextColor(TFT_GREENYELLOW, TFT_BLACK);
  tft.drawCentreString("http://192.168.4.1", 120, 116, &fonts::Font2);
  tft.setTextColor(TFT_LIGHTGREY, TFT_BLACK);
  tft.drawCentreString("2.4GHz WiFi only", 120, 156, &fonts::Font2);
  tft.drawCentreString("open in phone browser", 120, 184, &fonts::Font2);
}

static void startConfigAP() {
  if (apConfigActive) return;
  // 首次配网/强制配网只开 AP，避免自动回连旧热点；有保存的 WiFi 只连接失败时才用 AP+STA 重试。
  WiFi.mode(wifiRetrySta ? WIFI_AP_STA : WIFI_AP);
  bool apOk = WiFi.softAP(AP_SSID);
  Serial.printf("Config AP: %s ok=%d mode=%d ip=%s\n",
                AP_SSID, apOk ? 1 : 0, (int)WiFi.getMode(),
                WiFi.softAPIP().toString().c_str());
  dnsServer.start(53, "*", WiFi.softAPIP());
  apConfigActive = true;
  lastReconnect = millis();
  startWeb();
  showSetupInfo();
}

static void stopConfigAP() {
  if (!apConfigActive) return;
  dnsServer.stop();
  WiFi.softAPdisconnect(true);
  apConfigActive = false;
  WiFi.mode(WIFI_STA);
}

// 非阻塞发起 WiFi 连接：只调 WiFi.begin 就返回，不等结果。
// 连上后的 startWeb/startStaServices 由 loop 的 staConnected 分支处理，
// 20 秒超时则由 manageWiFiConnect() 开配网热点，全程不阻塞鱼缸渲染。
static void beginWiFiConnect() {
  if (prefs.getBool("forceSetup", false)) {
    prefs.putBool("forceSetup", false);
    Serial.println("Force setup AP requested");
    wifiRetrySta = false;
    startConfigAP();
    return;
  }

  String ssid = prefs.getString("wifiSsid", "");
  String pass = prefs.getString("wifiPass", "");
  if (ssid.length() == 0) {
    ssid = WIFI_SSID;
    pass = WIFI_PASSWORD;
  }
  if (ssid.length() == 0) {
    Serial.println("No WiFi credentials, starting setup AP");
    wifiRetrySta = false;
    startConfigAP();
    return;
  }

  wifiRetrySta = true;
  wifiConnecting = true;
  wifiConnectStart = millis();
  rgbLedSet(LED_CONNECTING);
  WiFi.mode(WIFI_STA);
  // modem sleep：随路由器 DTIM 间隙休眠射频，平均电流降 ~40-60mA。
  // Web 服务仍可访问（首包延迟略增），动画不受影响。
  WiFi.setSleep(true);
  WiFi.setAutoReconnect(true);
  WiFi.begin(ssid.c_str(), pass.c_str());
  Serial.printf("Connecting WiFi %s in background\n", ssid.c_str());
}

// 后台连接的收尾，loop 每圈调用一次：
//   连上 → 补一次开机 IP 定位（已保存过手动地址则跳过，避免每次开机
//          用 IP 定位覆盖用户手动选的地址，也省掉一次卡顿的 HTTPS 请求）
//   20 秒没连上 → 开配网热点，之后靠 loop 现有的 30 秒重连逻辑继续试。
static void manageWiFiConnect() {
  if (!wifiConnecting) return;
  if (WiFi.status() == WL_CONNECTED) {
    wifiConnecting = false;
    if (!bootLocateDone) {
      bootLocateDone = true;
      if (!weatherLocationValid) {
        Serial.println("Resolving province by IP...");
        locateByIP();
      }
    }
    return;
  }
  if (millis() - wifiConnectStart >= 20000) {
    wifiConnecting = false;
    Serial.println("WiFi connect timeout, starting setup AP");
    rgbLedSet(LED_OFFLINE);
    startConfigAP();
    lastReconnect = millis();
  }
}

void setup() {
  Serial.begin(115200);
  delay(200);
  rgbLedSet(LED_OFFLINE);
  randomSeed(esp_random());
  bootMs = millis();

  pinMode(BOOT_BUTTON_PIN, INPUT_PULLUP);
  BaseType_t buttonTaskOk = xTaskCreatePinnedToCore(bootButtonTask, "bootButton", 2048, nullptr, 1, nullptr, 1);
  if (buttonTaskOk != pdPASS) Serial.println("BOOT task create failed");

  prefs.begin("cybertank2", false);
  displayRotation = (uint8_t)(prefs.getUChar("screenRot", TFT_ROTATION) & 3);
  displayMirror = prefs.getBool("screenMirror", false);
  Serial.printf("Display rotation: %u, mirror=%s\n", displayRotation, displayMirror ? "yes" : "no");

  tft.init();
  tft.setRotation((displayRotation + (displayMirror ? 4 : 0)) & 7);
  tft.setSwapBytes(true);
  tft.fillScreen(TFT_BLACK);

  // 115KB 帧缓冲优先放 PSRAM，内部 RAM 留给 WiFi / HTTPS / 网页请求。
  frame = (uint16_t*)heap_caps_malloc(240 * 240 * sizeof(uint16_t),
                                      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  bool frameInPsram = (frame != nullptr);
  if (!frame) {
    frame = (uint16_t*)heap_caps_malloc(240 * 240 * sizeof(uint16_t), MALLOC_CAP_8BIT);
  }
  if (!frame) {
    Serial.println("FATAL: frame buffer allocation failed");
    while (true) delay(1000);
  }
  Serial.printf("Frame buffer: %s\n", frameInPsram ? "PSRAM" : "internal RAM");

  previewBuffer = (uint16_t*)heap_caps_malloc(PREVIEW_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!previewBuffer) previewBuffer = (uint16_t*)malloc(PREVIEW_BYTES);
  previewBuffer2 = (uint16_t*)heap_caps_malloc(PREVIEW_BYTES, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  if (!previewBuffer2) previewBuffer2 = (uint16_t*)heap_caps_malloc(PREVIEW_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!previewBuffer2) previewBuffer2 = (uint16_t*)malloc(PREVIEW_BYTES);
  Serial.printf("Preview buffer: %s, secondary: %s\n",
                previewBuffer ? "OK" : "none", previewBuffer2 ? "OK" : "none");

  // 时钟/天气用同一块缓冲做离屏绘制，推屏一次完成，避免整屏闪烁
  screenSprite.setColorDepth(16);
  screenSprite.setBuffer(frame, 240, 240, 16);

  loadLocation();
  loadSavedLocations();

  if (FFat.begin(true)) {
    gifFileExists = FFat.exists(GIF_PATH);
    if (gifFileExists) {
      File f = FFat.open(GIF_PATH, FILE_READ);
      if (f) {
        gifFileSize = f.size();
        f.close();
      }
    }
    loadImageInfo();
    loadCustomInfo();
    Serial.printf("FFat OK, GIF=%s (%u bytes), Image=%d张, Custom=%s (%u bytes)\n",
                  gifFileExists ? "yes" : "no", (unsigned)gifFileSize,
                  imageCount,
                  customFileExists ? "yes" : "no", (unsigned)customFileSize);
  } else {
    Serial.println("FFat mount failed");
  }

  tide::startTank(esp_random() & 65535);
  lastFrame = millis();
  lastReport = millis();

  // 鱼缸已在跑，最后才非阻塞发起 WiFi（loop 里收尾）：
  // 上电 1~2 秒即可看到画面，不再黑屏等网络。
  beginWiFiConnect();
}

void loop() {
  bool staConnected = (WiFi.status() == WL_CONNECTED);
  manageWiFiConnect();

  // RGB 状态灯：联机成功后熄灭省电，蓝=后台重连中，红=未联网/配网模式
  if (staConnected) rgbLedSet(LED_ONLINE);
  else if (wifiRetrySta && !apConfigActive) rgbLedSet(LED_CONNECTING);
  else rgbLedSet(LED_OFFLINE);

  if (staConnected) {
    if (!webStarted) {
      Serial.print("WiFi reconnected, IP=");
      Serial.println(WiFi.localIP());
      startWeb();
    }
    if (!staServicesStarted) startStaServices();
    if (apConfigActive) stopConfigAP();
  }

  if (webStarted) server.handleClient();
  if (apConfigActive) dnsServer.processNextRequest();

  if (!staConnected && wifiRetrySta && millis() - lastReconnect > 30000) {
    lastReconnect = millis();
    Serial.println("WiFi lost, reconnecting...");
    WiFi.reconnect();
  }

  if (wifiRebootAt && millis() >= wifiRebootAt) {
    Serial.println("Rebooting after WiFi config");
    ESP.restart();
  }

  handleBootCommands();
  maybeRotateLocation();

  if (currentMode == MODE_CLOCK) {
    uint32_t interval = hasPrecipitation() ? 100 : 1000;
    // 雷暴时保持 100ms 刷新率，让闪电视觉上连贯（降水判断已含 >=95）
    if (lastClockDraw == 0 || millis() - lastClockDraw >= interval) {
      lastClockDraw = millis();
      updateClock();
    }
    delay(1);
    return;
  }

  if (currentMode == MODE_FIREWORKS) {
    updateFireworks();
    delay(1);
    return;
  }

  if (currentMode == MODE_GIF) {
    updateGif();
    delay(1);
    return;
  }

  if (currentMode == MODE_IMAGE) {
    updateImage();
    delay(1);
    return;
  }

  if (currentMode == MODE_CUSTOM) {
    updateCustom();
    delay(1);
    return;
  }

  // 鲨鱼 / 水母 / 海龟 / 蝠鲼单独动态展示（海龟为光绘新作，其余来自 02_aquarium）。
  if (currentMode == MODE_SHARK || currentMode == MODE_JELLY || currentMode == MODE_MANTA ||
      currentMode == MODE_TURTLE) {
    uint32_t now = millis();
    uint32_t dt = now - lastFrame;
    if (dt < 33) {
      delay(1);
      return;
    }
    lastFrame = now;

    uint32_t step = (dt > 100) ? 100 : dt;
    if (currentMode == MODE_SHARK) tide::stepSharkScene(step * 0.001f);
    cyclePos += step / 24000.0f;
    if (cyclePos >= 1.0f) cyclePos -= 1.0f;

    int ray = (currentMode == MODE_SHARK) ? 4
            : (currentMode == MODE_JELLY) ? 0
            : (currentMode == MODE_TURTLE) ? 3 : 1;
    tide::render(ray, cyclePos);
    for (int i = 0; i < 240 * 240; ++i) {
      frame[i] = tide::colors[tide::light[i]];
    }
    if (currentMode == MODE_SHARK) tide::drawFood(frame);
    tft.pushImage(0, 0, 240, 240, frame);
    delay(1);
    return;
  }

  uint32_t now = millis();
  uint32_t dt = now - lastFrame;
  if (dt < 33) {
    delay(1);
    return;
  }
  lastFrame = now;

  uint32_t step = (dt > 100) ? 100 : dt;
  tide::stepTank(step * 0.001f);
  cyclePos += step / 24000.0f;
  if (cyclePos >= 1.0f) cyclePos -= 1.0f;

  composeFishFrame();

  ++frameCount;
  if (now - lastReport >= 5000) {
    Serial.printf("fps=%.1f heap=%u\n",
                  frameCount * 1000.0f / (now - lastReport),
                  (unsigned)ESP.getFreeHeap());
    frameCount = 0;
    lastReport = now;
  }
}
