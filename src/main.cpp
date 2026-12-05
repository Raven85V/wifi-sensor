// ============================================================
//  Wi-Fi датчик для SKYCAST (ESP32)
//  ------------------------------------------------------------
//  Что делает:
//   - читает BME280 (темп+влажность+давление), BMP280 (темп+давление)
//     или DS18B20 (только температура, 1-Wire);
//   - раз в N секунд отправляет значения на станцию SKYCAST:
//       POST /api/sensor (JSON: {"id":"...","k":"...","rssi":..,"s":[{"n":"...","t":..,"h":..,"p":..}]})
//       с резервным вариантом GET /api/sensor?id=...&n=...&t=...&h=...&p=...&k=...&rssi=...
//   - настройка сети, ключа станции и адреса — через точку доступа
//     "Sensor-Setup" (пароль не нужен) и страницу 192.168.4.1;
//   - после сохранения настроек перезагружается и работает сам.
//
//  Подключение BME280/BMP280 (I2C):
//      VCC -> 3.3 В, GND -> GND, SDA -> GPIO21, SCL -> GPIO22
//  DS18B20 (необязательно):
//      VDD -> 3.3 В, GND -> GND, DATA -> GPIO4, подтяжка 4.7 кОм к 3.3 В
//  Светодиод статуса: GPIO2 (встроенный на большинстве плат).
// ============================================================

#include <Arduino.h>
#include <WiFi.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <Preferences.h>
#include <Wire.h>
#include <Adafruit_BME280.h>
#include <Adafruit_BMP280.h>
#include <OneWire.h>
#include <DallasTemperature.h>
#include <HTTPClient.h>
#include <math.h>

// ---------------- пины ----------------
#define I2C_SDA_PIN   21
#define I2C_SCL_PIN   22
#define ONEWIRE_PIN   4
#define STATUS_LED    2

// ---------------- настройки по умолчанию ----------------
static const char *AP_SSID = "Sensor-Setup";

Preferences prefs;
WebServer web(80);
DNSServer dns;

String cfgSsid, cfgPass, cfgServer, cfgId, cfgSubName, cfgKey;
uint16_t cfgPort = 80;
uint32_t cfgInterval = 60;      // секунд

Adafruit_BME280 bme;
Adafruit_BMP280 bmp;
OneWire oneWire(ONEWIRE_PIN);
DallasTemperature ds18(&oneWire);

enum SensorKind { SK_NONE, SK_BME280, SK_BMP280, SK_DS18B20 };
SensorKind kind = SK_NONE;
uint8_t i2cAddr = 0;

bool apMode = false;
uint32_t lastSend = 0;
uint32_t sentOk = 0, sentErr = 0;
String lastStatus = "ожидание";

static String jsonEscape(const String &s) {
  String out;
  out.reserve(s.length() + 8);
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c == '\\') out += "\\\\";
    else if (c == '"') out += "\\\"";
    else if (c == '\n') out += "\\n";
    else if (c == '\r') out += "\\r";
    else out += c;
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

// ---------------- сохранение настроек ----------------
void loadConfig() {
  prefs.begin("sensor", true);
  cfgSsid     = prefs.getString("ssid", "");
  cfgPass     = prefs.getString("pass", "");
  cfgServer   = prefs.getString("server", "192.168.1.172");
  cfgPort     = (uint16_t)prefs.getUInt("port", 80);
  cfgId       = prefs.getString("id", "sensor1");
  cfgSubName  = prefs.getString("sub", "");
  cfgKey      = prefs.getString("key", "");
  cfgInterval = prefs.getUInt("interval", 60);
  prefs.end();

  cfgId.trim();
  cfgSubName.trim();
  cfgKey.trim();
  if (cfgId.length() == 0) cfgId = "sensor1";
  if (cfgPort == 0) cfgPort = 80;
  if (cfgInterval < 10) cfgInterval = 10;
  if (cfgInterval > 3600) cfgInterval = 3600;
}

void saveConfig(const String &ssid, const String &pass, const String &server, uint16_t port,
                const String &id, const String &subName, const String &key, uint32_t interval) {
  prefs.begin("sensor", false);
  prefs.putString("ssid", ssid);
  prefs.putString("pass", pass);
  prefs.putString("server", server);
  prefs.putUInt("port", port);
  prefs.putString("id", id);
  prefs.putString("sub", subName);
  prefs.putString("key", key);
  prefs.putUInt("interval", interval);
  prefs.end();
}

// ---------------- веб-страница настройки ----------------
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
  h += "<label>Wi-Fi сеть (2.4 ГГц)</label><input name='ssid' value='" + jsonEscape(cfgSsid) + "'>";
  h += "<label>Пароль Wi-Fi</label><input name='pass' type='password' value='" + jsonEscape(cfgPass) + "'>";
  h += "<label>IP станции SKYCAST</label><input name='server' value='" + jsonEscape(cfgServer) + "'>";
  h += "<label>Порт станции</label><input name='port' type='number' min='1' max='65535' value='" + String(cfgPort) + "'>";
  h += "<label>Узел (id)</label><input name='id' value='" + jsonEscape(cfgId) + "'>";
  h += "<label>Имя датчика (n, пусто = авто)</label><input name='sub' value='" + jsonEscape(cfgSubName) + "'>";
  h += "<label>Ключ приёма станции (k)</label><input name='key' type='password' value='" + jsonEscape(cfgKey) + "'>";
  h += "<label>Интервал отправки, сек</label><input name='interval' type='number' min='10' max='3600' value='" + String(cfgInterval) + "'>";
  h += "<button type='submit'>Сохранить и перезагрузить</button></form>"
       "<p class='hint'>В SKYCAST датчик появится под ключом <code>id/n</code> на странице <code>/settings/sensors</code>.</p>"
       "<p class='hint'>Найдено: ";
  h += (kind == SK_BME280 ? "BME280" : kind == SK_BMP280 ? "BMP280" :
        kind == SK_DS18B20 ? "DS18B20" : "нет");
  h += " | отправлено: " + String(sentOk) + ", ошибок: " + String(sentErr) +
       " | статус: " + jsonEscape(lastStatus) + "</p></div></body></html>";
  return h;
}

void handleRoot() { web.send(200, "text/html; charset=utf-8", htmlPage()); }

void handleSave() {
  String ssid = web.arg("ssid");
  String pass = web.arg("pass");
  String server = web.arg("server");
  uint16_t port = (uint16_t)web.arg("port").toInt();
  String id = web.arg("id");
  String subName = web.arg("sub");
  String key = web.arg("key");
  uint32_t interval = web.arg("interval").toInt();

  server.trim();
  id.trim();
  subName.trim();
  key.trim();
  if (port == 0) port = 80;
  if (id.length() == 0) id = "sensor1";
  if (interval < 10) interval = 10;
  if (interval > 3600) interval = 3600;

  saveConfig(ssid, pass, server, port, id, subName, key, interval);
  web.send(200, "text/html; charset=utf-8",
           "<!DOCTYPE html><html><head><meta charset='utf-8'>"
           "<meta http-equiv='refresh' content='6;url=/'></head>"
           "<body style='font-family:sans-serif'><h2>Сохранено</h2>"
           "<p>Перезагрузка и подключение к сети…</p></body></html>");
  delay(800);
  ESP.restart();
}

// ---------------- поиск датчика ----------------
void initSensors() {
  Wire.begin(I2C_SDA_PIN, I2C_SCL_PIN);
  if (bme.begin(0x76) || bme.begin(0x77)) {
    kind = SK_BME280;
    i2cAddr = 0x76;
    Serial.println("BME280");
    return;
  }
  if (bmp.begin(0x76) || bmp.begin(0x77)) {
    kind = SK_BMP280;
    i2cAddr = 0x76;
    Serial.println("BMP280");
    return;
  }
  ds18.begin();
  if (ds18.getDeviceCount() > 0) {
    kind = SK_DS18B20;
    Serial.println("DS18B20");
    return;
  }
  kind = SK_NONE;
  Serial.println("Датчик не найден");
}

static String defaultSubName() {
  if (cfgSubName.length() > 0) return cfgSubName;
  switch (kind) {
    case SK_BME280: return "bme1";
    case SK_BMP280: return "bmp1";
    case SK_DS18B20: return "ds1";
    default: return "s1";
  }
}

bool readValues(float &t, float &h, float &p) {
  switch (kind) {
    case SK_BME280:
      t = bme.readTemperature();
      h = bme.readHumidity();
      p = bme.readPressure() / 100.0f;   // Па -> гПа (как ждёт /api/sensor у SKYCAST)
      if (!isnan(t) && (t < -80.0f || t > 100.0f)) t = NAN;
      if (!isnan(h) && (h < 0.0f || h > 100.0f)) h = NAN;
      if (!isnan(p) && (p < 300.0f || p > 1100.0f)) p = NAN;
      return !isnan(t) || !isnan(h) || !isnan(p);
    case SK_BMP280:
      t = bmp.readTemperature();
      h = NAN;
      p = bmp.readPressure() / 100.0f;
      if (!isnan(t) && (t < -80.0f || t > 100.0f)) t = NAN;
      if (!isnan(p) && (p < 300.0f || p > 1100.0f)) p = NAN;
      return !isnan(t) || !isnan(p);
    case SK_DS18B20:
      ds18.requestTemperatures();
      t = ds18.getTempCByIndex(0);
      h = NAN;
      p = NAN;
      return isfinite(t) && t > -80.0f && t < 100.0f;
    default:
      return false;
  }
}

static String baseUrl() {
  String host = cfgServer;
  if (host.startsWith("http://")) host.remove(0, 7);
  while (host.endsWith("/")) host.remove(host.length() - 1);
  if (cfgPort != 80 && host.indexOf(':') < 0) {
    host += ":" + String(cfgPort);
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

  const String sub = defaultSubName();
  const int rssi = (WiFi.status() == WL_CONNECTED) ? (int)WiFi.RSSI() : 0;
  const String url = baseUrl();

  String body = "{\"id\":\"" + jsonEscape(cfgId) + "\"";
  if (cfgKey.length() > 0) body += ",\"k\":\"" + jsonEscape(cfgKey) + "\"";
  body += ",\"rssi\":" + String(rssi) + ",\"s\":[{\"n\":\"" + jsonEscape(sub) + "\"";
  if (!isnan(t)) body += ",\"t\":" + String(t, 2);
  if (!isnan(h)) body += ",\"h\":" + String(h, 1);
  if (!isnan(p)) body += ",\"p\":" + String(p, 1);
  body += "}]}";

  HTTPClient http;
  http.setTimeout(6000);
  http.setReuse(false);
  int code = -1;

  if (http.begin(url)) {
    http.addHeader("Content-Type", "application/json");
    code = http.POST(body);
    http.end();
  }

  // Запасной вариант GET /api/sensor если POST не принят
  if (code < 200 || code >= 300) {
    String getUrl = url + "?id=" + urlEncode(cfgId) + "&n=" + urlEncode(sub) + "&rssi=" + String(rssi);
    if (cfgKey.length() > 0) getUrl += "&k=" + urlEncode(cfgKey);
    if (!isnan(t)) getUrl += "&t=" + String(t, 2);
    if (!isnan(h)) getUrl += "&h=" + String(h, 1);
    if (!isnan(p)) getUrl += "&p=" + String(p, 1);
    if (http.begin(getUrl)) {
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

// ---------------- точка доступа ----------------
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

// ---------------- основной цикл ----------------
void setup() {
  Serial.begin(115200);
  delay(200);
  pinMode(STATUS_LED, OUTPUT);
  digitalWrite(STATUS_LED, LOW);

  loadConfig();
  initSensors();

  Serial.printf("Wi-Fi: %s | SKYCAST: %s:%u | id: %s/%s\n",
                cfgSsid.c_str(), cfgServer.c_str(), cfgPort, cfgId.c_str(), defaultSubName().c_str());

  if (cfgSsid.length() == 0) { startAP(); return; }

  WiFi.mode(WIFI_STA);
  WiFi.begin(cfgSsid.c_str(), cfgPass.c_str());
  uint32_t start = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - start < 20000) {
    digitalWrite(STATUS_LED, !digitalRead(STATUS_LED));
    delay(250);
  }
  digitalWrite(STATUS_LED, LOW);

  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("Не удалось подключиться — режим настройки");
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

  if (millis() - lastSend >= cfgInterval * 1000UL) {
    lastSend = millis();
    sendValues();
    digitalWrite(STATUS_LED, HIGH);
    delay(30);
    digitalWrite(STATUS_LED, LOW);
  }
}
