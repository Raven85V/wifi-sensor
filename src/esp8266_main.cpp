// ============================================================
//  Wi-Fi датчик для SKYCAST — ESP8266 (NodeMCU / Wemos D1 mini)
//  ------------------------------------------------------------
//  Пины:
//    BME280/BMP280: SDA = D2 (GPIO4), SCL = D1 (GPIO5), 3.3 В
//    DS18B20:       DATA = D5 (GPIO14), подтяжка 4.7 кОм к 3.3 В
//    Светодиод:     D4 (GPIO2), встроенный, активный уровень LOW
//
//  Настройка: при первом включении поднимается точка доступа
//  "Sensor-Setup" (без пароля). Подключитесь и откройте 192.168.4.1.
//  Данные уходят на SKYCAST: POST /api/sensor (JSON) с резервным GET.
// ============================================================

#include <Arduino.h>
#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <ESP8266HTTPClient.h>
#include <DNSServer.h>
#include <EEPROM.h>
#include <Wire.h>
#include <Adafruit_BME280.h>
#include <Adafruit_BMP280.h>
#include <OneWire.h>
#include <DallasTemperature.h>
#include <math.h>

#define I2C_SDA_PIN   4     // D2
#define I2C_SCL_PIN   5     // D1
#define ONEWIRE_PIN   14    // D5
#define STATUS_LED    2     // D4, активный LOW

static const char *AP_SSID = "Sensor-Setup";

struct Config {
  uint32_t magic;
  char ssid[33];
  char pass[65];
  char server[48];
  char id[32];
  uint32_t interval;
  uint16_t port;
  char sub[24];
  char key[33];
};
static const uint32_t CFG_MAGIC = 0x534B5931;   // "SKY1"
Config cfg;

ESP8266WebServer web(80);
DNSServer dns;

Adafruit_BME280 bme;
Adafruit_BMP280 bmp;
OneWire oneWire(ONEWIRE_PIN);
DallasTemperature ds18(&oneWire);

enum SensorKind { SK_NONE, SK_BME280, SK_BMP280, SK_DS18B20 };
SensorKind kind = SK_NONE;

bool apMode = false;
uint32_t lastSend = 0, sentOk = 0, sentErr = 0;
String lastStatus = "ожидание";

void ledOn()  { digitalWrite(STATUS_LED, LOW); }
void ledOff() { digitalWrite(STATUS_LED, HIGH); }

static String jsonEscape(const char *s) {
  String out;
  if (!s) return out;
  for (const char *p = s; *p; p++) {
    if (*p == '\\') out += "\\\\";
    else if (*p == '"') out += "\\\"";
    else if (*p == '\n') out += "\\n";
    else if (*p == '\r') out += "\\r";
    else out += *p;
  }
  return out;
}

static String urlEncode(const String &s) {
  static const char *hex = "0123456789ABCDEF";
  String out;
  out.reserve(s.length() * 3);
  for (size_t i = 0; i < s.length(); i++) {
    uint8_t c = (uint8_t)s[i];
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
        c == '-' || c == '_' || c == '.' || c == '~') {
      out += (char)c;
    } else if (c == ' ') {
      out += "%20";
    } else {
      out += '%';
      out += hex[(c >> 4) & 0x0F];
      out += hex[c & 0x0F];
    }
  }
  return out;
}

static const char *defaultSubName() {
  if (cfg.sub[0]) return cfg.sub;
  switch (kind) {
    case SK_BME280: return "bme1";
    case SK_BMP280: return "bmp1";
    case SK_DS18B20: return "ds1";
    default: return "s1";
  }
}

void loadConfig() {
  EEPROM.begin(sizeof(Config));
  EEPROM.get(0, cfg);
  if (cfg.magic != CFG_MAGIC) {
    memset(&cfg, 0, sizeof(cfg));
    cfg.magic = CFG_MAGIC;
    strncpy(cfg.server, "192.168.1.172", sizeof(cfg.server) - 1);
    strncpy(cfg.id, "sensor1", sizeof(cfg.id) - 1);
    cfg.interval = 60;
    cfg.port = 80;
    EEPROM.put(0, cfg);
    EEPROM.commit();
  }
  if (!cfg.id[0]) strncpy(cfg.id, "sensor1", sizeof(cfg.id) - 1);
  if (cfg.port == 0) cfg.port = 80;
  if (cfg.interval < 10) cfg.interval = 10;
  if (cfg.interval > 3600) cfg.interval = 3600;
}

void saveConfig() {
  EEPROM.put(0, cfg);
  EEPROM.commit();
}

String htmlPage() {
  String h = F("<!DOCTYPE html><html lang='ru'><head><meta charset='utf-8'>"
               "<meta name='viewport' content='width=device-width, initial-scale=1'>"
               "<title>Wi-Fi датчик SKYCAST</title><style>"
               "body{font-family:system-ui,Arial;margin:0;background:#111;color:#eee}"
               ".wrap{max-width:440px;margin:20px auto;padding:0 14px}"
               "h1{font-size:20px}label{display:block;margin:12px 0 4px;color:#9cf}"
               "input{width:100%;box-sizing:border-box;padding:10px;border-radius:8px;border:1px solid #444;"
               "background:#1b1b1b;color:#eee;font-size:16px}"
               "button{margin-top:18px;width:100%;padding:12px;border:0;border-radius:8px;"
               "background:#27ae60;color:#fff;font-size:16px}"
               ".hint{color:#888;font-size:13px;margin-top:8px}</style></head><body>"
               "<div class='wrap'><h1>Wi-Fi датчик SKYCAST</h1>"
               "<form method='POST' action='/save'>");
  h += "<label>Wi-Fi сеть (2.4 ГГц)</label><input name='ssid' value='" + jsonEscape(cfg.ssid) + "'>";
  h += "<label>Пароль Wi-Fi</label><input name='pass' type='password' value='" + jsonEscape(cfg.pass) + "'>";
  h += "<label>IP станции SKYCAST</label><input name='server' value='" + jsonEscape(cfg.server) + "'>";
  h += "<label>Порт станции</label><input name='port' type='number' min='1' max='65535' value='" + String(cfg.port) + "'>";
  h += "<label>Узел (id)</label><input name='id' value='" + jsonEscape(cfg.id) + "'>";
  h += "<label>Имя датчика (n, пусто = авто)</label><input name='sub' value='" + jsonEscape(cfg.sub) + "'>";
  h += "<label>Ключ приёма станции (k)</label><input name='key' type='password' value='" + jsonEscape(cfg.key) + "'>";
  h += "<label>Интервал отправки, сек</label><input name='interval' type='number' min='10' max='3600' value='" + String(cfg.interval) + "'>";
  h += "<button type='submit'>Сохранить и перезагрузить</button></form>"
       "<p class='hint'>В SKYCAST датчик появится под ключом <code>id/n</code> на странице <code>/settings/sensors</code>.</p>"
       "<p class='hint'>Найдено: ";
  h += (kind == SK_BME280 ? "BME280" : kind == SK_BMP280 ? "BMP280" :
        kind == SK_DS18B20 ? "DS18B20" : "нет");
  h += " | отправлено: " + String(sentOk) + ", ошибок: " + String(sentErr) +
       " | статус: " + jsonEscape(lastStatus.c_str()) + "</p></div></body></html>";
  return h;
}

void handleRoot() { web.send(200, "text/html; charset=utf-8", htmlPage()); }

void handleSave() {
  String ssid = web.arg("ssid");
  String pass = web.arg("pass");
  String server = web.arg("server");
  uint16_t port = (uint16_t)web.arg("port").toInt();
  String id = web.arg("id");
  String sub = web.arg("sub");
  String key = web.arg("key");
  uint32_t interval = web.arg("interval").toInt();

  server.trim();
  id.trim();
  sub.trim();
  key.trim();
  if (port == 0) port = 80;
  if (interval < 10) interval = 10;
  if (interval > 3600) interval = 3600;

  memset(&cfg, 0, sizeof(cfg));
  cfg.magic = CFG_MAGIC;
  strncpy(cfg.ssid, ssid.c_str(), sizeof(cfg.ssid) - 1);
  strncpy(cfg.pass, pass.c_str(), sizeof(cfg.pass) - 1);
  strncpy(cfg.server, server.c_str(), sizeof(cfg.server) - 1);
  strncpy(cfg.id, id.length() ? id.c_str() : "sensor1", sizeof(cfg.id) - 1);
  strncpy(cfg.sub, sub.c_str(), sizeof(cfg.sub) - 1);
  strncpy(cfg.key, key.c_str(), sizeof(cfg.key) - 1);
  cfg.interval = interval;
  cfg.port = port;
  saveConfig();

  web.send(200, "text/html; charset=utf-8",
           "<!DOCTYPE html><html><head><meta charset='utf-8'>"
           "<meta http-equiv='refresh' content='6;url=/'></head>"
           "<body style='font-family:sans-serif'><h2>Сохранено</h2>"
           "<p>Перезагрузка и подключение к сети…</p></body></html>");
  delay(800);
  ESP.restart();
}

void initSensors() {
  Wire.begin(I2C_SDA_PIN, I2C_SCL_PIN);
  if (bme.begin(0x76) || bme.begin(0x77)) { kind = SK_BME280; Serial.println("BME280"); return; }
  if (bmp.begin(0x76) || bmp.begin(0x77)) { kind = SK_BMP280; Serial.println("BMP280"); return; }
  ds18.begin();
  if (ds18.getDeviceCount() > 0) { kind = SK_DS18B20; Serial.println("DS18B20"); return; }
  kind = SK_NONE;
  Serial.println("Датчик не найден");
}

bool readValues(float &t, float &h, float &p) {
  switch (kind) {
    case SK_BME280:
      t = bme.readTemperature(); h = bme.readHumidity(); p = bme.readPressure() / 100.0f;
      if (!isnan(t) && (t < -80.0f || t > 100.0f)) t = NAN;
      if (!isnan(h) && (h < 0.0f || h > 100.0f)) h = NAN;
      if (!isnan(p) && (p < 300.0f || p > 1100.0f)) p = NAN;
      return !isnan(t) || !isnan(h) || !isnan(p);
    case SK_BMP280:
      t = bmp.readTemperature(); h = NAN; p = bmp.readPressure() / 100.0f;
      if (!isnan(t) && (t < -80.0f || t > 100.0f)) t = NAN;
      if (!isnan(p) && (p < 300.0f || p > 1100.0f)) p = NAN;
      return !isnan(t) || !isnan(p);
    case SK_DS18B20:
      ds18.requestTemperatures();
      t = ds18.getTempCByIndex(0); h = NAN; p = NAN;
      return isfinite(t) && t > -80.0f && t < 100.0f;
    default:
      return false;
  }
}

static String baseUrl() {
  String host = String(cfg.server);
  if (host.startsWith("http://")) host.remove(0, 7);
  while (host.endsWith("/")) host.remove(host.length() - 1);
  if (cfg.port != 80 && host.indexOf(':') < 0) {
    host += ":" + String(cfg.port);
  }
  return "http://" + host + "/api/sensor";
}

void sendValues() {
  float t = NAN, h = NAN, p = NAN;
  if (!readValues(t, h, p)) {
    sentErr++;
    lastStatus = "нет данных датчика";
    return;
  }

  const char *sub = defaultSubName();
  const int rssi = (WiFi.status() == WL_CONNECTED) ? (int)WiFi.RSSI() : 0;
  const String url = baseUrl();

  String body = "{\"id\":\"" + jsonEscape(cfg.id) + "\"";
  if (cfg.key[0]) body += ",\"k\":\"" + jsonEscape(cfg.key) + "\"";
  body += ",\"rssi\":" + String(rssi) + ",\"s\":[{\"n\":\"" + jsonEscape(sub) + "\"";
  if (!isnan(t)) body += ",\"t\":" + String(t, 2);
  if (!isnan(h)) body += ",\"h\":" + String(h, 1);
  if (!isnan(p)) body += ",\"p\":" + String(p, 1);
  body += "}]}";

  HTTPClient http;
  http.setTimeout(6000);
  WiFiClient client;
  int code = -1;

  if (http.begin(client, url)) {
    http.addHeader("Content-Type", "application/json");
    code = http.POST(body);
    http.end();
  }

  if (code < 200 || code >= 300) {
    String getUrl = url + "?id=" + urlEncode(String(cfg.id)) + "&n=" + urlEncode(String(sub)) + "&rssi=" + String(rssi);
    if (cfg.key[0]) getUrl += "&k=" + urlEncode(String(cfg.key));
    if (!isnan(t)) getUrl += "&t=" + String(t, 2);
    if (!isnan(h)) getUrl += "&h=" + String(h, 1);
    if (!isnan(p)) getUrl += "&p=" + String(p, 1);
    if (http.begin(client, getUrl)) {
      code = http.GET();
      http.end();
    }
  }

  if (code >= 200 && code < 300) {
    sentOk++;
    lastStatus = "HTTP " + String(code);
  } else {
    sentErr++;
    lastStatus = "ошибка " + String(code);
  }
  Serial.printf("SKYCAST %s -> %d (ok %lu / err %lu)\n", url.c_str(), code,
                (unsigned long)sentOk, (unsigned long)sentErr);
}

void startAP() {
  apMode = true;
  WiFi.mode(WIFI_AP);
  WiFi.softAP(AP_SSID);
  delay(200);
  dns.start(53, "*", WiFi.softAPIP());
  web.on("/", handleRoot);
  web.on("/save", handleSave);
  web.onNotFound([]() { web.send(200, "text/html; charset=utf-8", htmlPage()); });
  web.begin();
  Serial.print("AP: ");
  Serial.println(WiFi.softAPIP());
}

void setup() {
  Serial.begin(115200);
  delay(200);
  pinMode(STATUS_LED, OUTPUT);
  ledOff();

  loadConfig();
  initSensors();

  Serial.printf("Wi-Fi: %s | SKYCAST: %s:%u | id: %s/%s\n",
                cfg.ssid, cfg.server, cfg.port, cfg.id, defaultSubName());

  if (strlen(cfg.ssid) == 0) { startAP(); return; }

  WiFi.mode(WIFI_STA);
  WiFi.begin(cfg.ssid, cfg.pass);
  uint32_t start = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - start < 20000) {
    ledOn(); delay(120); ledOff(); delay(120);
  }
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("Нет связи — режим настройки");
    startAP();
    return;
  }
  Serial.print("IP: ");
  Serial.println(WiFi.localIP());

  web.on("/", handleRoot);
  web.on("/save", handleSave);
  web.begin();

  sendValues();
  lastSend = millis();
}

void loop() {
  if (apMode) {
    dns.processNextRequest();
    web.handleClient();
    return;
  }
  web.handleClient();
  if (millis() - lastSend >= cfg.interval * 1000UL) {
    lastSend = millis();
    sendValues();
    ledOn(); delay(40); ledOff();
  }
}
