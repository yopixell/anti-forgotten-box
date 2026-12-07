#include <ESP8266WiFi.h>
#include <WiFiClientSecure.h>
#include <UniversalTelegramBot.h>
#include <ArduinoJson.h>
#include <HX711.h>
#include <math.h>

// ============ KONFIGURASI ============
const char* WIFI_SSID     = "wi-fi name";
const char* WIFI_PASSWORD = "wi-fi passwd";
#define BOT_TOKEN   "tokenBotTele"   // GANTI DENGAN TOKEN ASLI!
#define CHAT_ID     "chatId"    // GANTI DENGAN ID TELEGRAM ASLI

// ============ PIN ============
#define HX711_DT       D2
#define HX711_SCK      D7
#define RELAY_PIN      D1
#define LED_GREEN      D8
#define LED_YELLOW     D6

#define RELAY_LOCK_LEVEL    HIGH
#define RELAY_UNLOCK_LEVEL  LOW

// ============ TIMER ============
#define CALIBRATION_FACTOR       407.50f
#define UNLOCK_PULSE_MS          5000UL
#define REMINDER_TIME_MS         120000UL  // 2 MENIT
#define AUTO_RETARE_MS           120000UL
#define AUTO_RETARE_THRESHOLD    2.0f

#define WIFI_RECONNECT_INTERVAL_MS  15000UL
#define TELEGRAM_POLL_ACTIVE_MS     1200UL
#define TELEGRAM_POLL_IDLE_MS       2500UL
#define TELEGRAM_SEND_GAP_MS        1100UL
#define TELEGRAM_RETRY_MS           3000UL
#define TELEGRAM_HTTP_TIMEOUT_MS    1800UL

#define TARE_SAMPLES                6
#define TARE_TIMEOUT_MS             12000UL

// ============ FUZZY LOGIC (Internal) ============
#define FUZZY_W_ZERO                3.0f
#define FUZZY_W_LIGHT               8.0f
#define FUZZY_W_MEDIUM              30.0f
#define FUZZY_W_HEAVY               100.0f
#define FUZZY_HEAVY_BYPASS          100.0f
#define FUZZY_STABLE_LO             2.0f
#define FUZZY_STABLE_HI             10.0f
#define FUZZY_DUR_NEW               500UL
#define FUZZY_DUR_LAMA              2000UL
#define FUZZY_CONFIDENCE_THRESHOLD  0.55f

#define STAB_WINDOW                 10

// ============ OBJECT ============
BearSSL::WiFiClientSecure client;
BearSSL::Session tlsSession;
UniversalTelegramBot bot(BOT_TOKEN, client);
HX711 scale;

// ============ STATE ============
bool isLocked = true;
bool packageInside = false;
bool hx711Available = false;
bool wifiWasConnected = false;
bool updatesFlushed = false;

float lastWeightG = 0.0f;
float confidence = 0.0f;

unsigned long packageSince = 0;
unsigned long lastReminderTime = 0;
unsigned long unlockStart = 0;
unsigned long stableZeroSince = 0;
unsigned long lastBotCheck = 0;
unsigned long lastSerialPrint = 0;
unsigned long lastWiFiReconnect = 0;
unsigned long stateSince = 0;
float stateBaseWeight = 0.0f;

float stabWindow[STAB_WINDOW];
uint8_t stabIdx = 0;
uint8_t stabCount = 0;

bool tareActive = false;
bool tareForce = false;
bool tareNotify = false;
uint8_t tareCount = 0;
int64_t tareSumRaw = 0;
unsigned long tareStarted = 0;

String outbox[6];
uint8_t outHead = 0, outTail = 0, outCount = 0;
uint8_t sendRetry = 0;
unsigned long nextSendAt = 0;
bool preferPoll = true;

// ============ PROTOTYPES ============
float minf(float a, float b);
float fuzzyTrap(float x, float a, float b, float c, float d);
float muWeightLight(float w);
float muWeightMedium(float w);
float muWeightHeavy(float w);
float muStability(float stdDev);
float muDuration(unsigned long ms);
float computeStdDev();
float fuzzyEvaluate(float gram, float stdDev, unsigned long durationMs);
void checkWiFi();
void checkHX711();
void serviceTare();
void startTare(bool force, bool notify);
void resetSensorState();
void readLoadcell();
void onPackageChanged();
void handleUnlockPulse();
void handleReminder();
void updateLEDs();
void setLock(bool lock);
void handleTare();
void handleForceTare();
void dropHead();
void queueMsg(const String& message);
void serviceTelegram();
void processOutbox();
void checkTelegram();
void handleCommand(String cmd);
bool readHttpLine(String& line, unsigned long deadline);
bool sendTelegramMessageFast(const String& message);

// ============ FUZZY LOGIC ============
float minf(float a, float b) { return (a < b) ? a : b; }

float fuzzyTrap(float x, float a, float b, float c, float d) {
  if (x <= a || x >= d) return 0.0f;
  if (x >= b && x <= c) return 1.0f;
  if (x < b) return (x - a) / (b - a);
  return (d - x) / (d - c);
}

float muWeightLight(float w)  { return fuzzyTrap(w, FUZZY_W_ZERO, FUZZY_W_LIGHT, FUZZY_W_MEDIUM, FUZZY_W_MEDIUM + 5.0f); }
float muWeightMedium(float w) { return fuzzyTrap(w, FUZZY_W_LIGHT, FUZZY_W_MEDIUM, FUZZY_W_HEAVY, FUZZY_W_HEAVY + 50.0f); }
float muWeightHeavy(float w)  { return fuzzyTrap(w, FUZZY_W_MEDIUM, FUZZY_W_HEAVY, FUZZY_W_HEAVY + 50.0f, FUZZY_W_HEAVY + 200.0f); }

float muStability(float stdDev) {
  if (stdDev < FUZZY_STABLE_LO) return 1.0f;
  if (stdDev > FUZZY_STABLE_HI) return 0.0f;
  return 1.0f - (stdDev - FUZZY_STABLE_LO) / (FUZZY_STABLE_HI - FUZZY_STABLE_LO);
}

float muDuration(unsigned long ms) {
  if (ms < FUZZY_DUR_NEW) return 0.0f;
  if (ms > FUZZY_DUR_LAMA) return 1.0f;
  return (float)(ms - FUZZY_DUR_NEW) / (float)(FUZZY_DUR_LAMA - FUZZY_DUR_NEW);
}

float computeStdDev() {
  if (stabCount < 2) return 0.0f;
  float sum = 0.0f, sumSq = 0.0f;
  for (uint8_t i = 0; i < stabCount; i++) {
    sum += stabWindow[i];
    sumSq += stabWindow[i] * stabWindow[i];
  }
  float mean = sum / (float)stabCount;
  float variance = (sumSq / (float)stabCount) - (mean * mean);
  return (variance > 0.0f) ? sqrtf(variance) : 0.0f;
}

float fuzzyEvaluate(float gram, float stdDev, unsigned long durationMs) {
  if (gram < FUZZY_W_ZERO) return 0.0f;
  float wL = muWeightLight(gram), wM = muWeightMedium(gram), wH = muWeightHeavy(gram);
  float stab = muStability(stdDev), dur = muDuration(durationMs);

  float r1 = wH;
  float r2 = minf(wM, stab) * 0.95f;
  float r3 = minf(wM, dur) * 0.85f;
  float r4 = minf(minf(wL, stab), dur) * 0.75f;
  float r5 = minf(minf(wL, stab), 1.0f - dur + 0.5f) * 0.55f;
  float r6 = minf(wL, 1.0f - stab) * 0.15f;
  float r7 = minf(stab, 1.0f - dur) * 0.35f;

  float result = r1;
  if (r2 > result) result = r2;
  if (r3 > result) result = r3;
  if (r4 > result) result = r4;
  if (r5 > result) result = r5;
  if (r6 > result) result = r6;
  if (r7 > result) result = r7;
  if (gram > FUZZY_HEAVY_BYPASS && result < 0.95f) result = 0.95f;
  return result;
}

// ============ SETUP ============
void setup() {
  Serial.begin(115200);
  delay(1500); // Jeda agar Serial Monitor sempat terbuka
  Serial.println(F("\n\n=== ANTI-FORGOTTEN BOX v14 ==="));
  Serial.println(F("Memulai inisialisasi sistem..."));

  pinMode(RELAY_PIN, OUTPUT);
  pinMode(LED_GREEN, OUTPUT);
  pinMode(LED_YELLOW, OUTPUT);
  digitalWrite(RELAY_PIN, RELAY_LOCK_LEVEL);
  digitalWrite(LED_GREEN, LOW);
  digitalWrite(LED_YELLOW, LOW);

  scale.begin(HX711_DT, HX711_SCK);
  scale.set_scale(CALIBRATION_FACTOR);

  for (uint8_t i = 0; i < STAB_WINDOW; i++) stabWindow[i] = 0.0f;

  stateSince = millis();
  packageSince = millis();
  lastReminderTime = millis();

  WiFi.mode(WIFI_STA);
  WiFi.setSleepMode(WIFI_NONE_SLEEP);
  WiFi.setOutputPower(20.5f);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  Serial.print(F("Menghubungkan WiFi"));
  
  client.setInsecure();
  client.setSession(&tlsSession);
  client.setTimeout(1500);

  bot.longPoll = 0;
  bot.waitForResponse = 1200;
}

// ============ LOOP ============
void loop() {
  checkWiFi();
  checkHX711();
  serviceTare();
  readLoadcell();
  handleUnlockPulse();
  handleReminder();

  if (millis() - lastSerialPrint >= 1000UL) {
    lastSerialPrint = millis();
    Serial.print(F("[STATUS] Berat: ")); Serial.print(lastWeightG, 1);
    Serial.print(F("g | ")); Serial.print(packageInside ? F("ADA PAKET") : F("KOSONG"));
    Serial.print(F(" | ")); Serial.print(tareActive ? F("TARE") : (isLocked ? F("TERKUNCI") : F("TERBUKA")));
    Serial.println();
  }

  serviceTelegram();
  serviceTare();
  yield();
}

// ============ WIFI & SENSOR ============
void checkWiFi() {
  unsigned long now = millis();
  if (WiFi.status() == WL_CONNECTED) {
    if (!wifiWasConnected) {
      wifiWasConnected = true;
      updatesFlushed = false;
      lastBotCheck = 0;
      Serial.println(F("\n[WIFI] Terhubung!"));
      Serial.print(F("[WIFI] IP Address: ")); Serial.println(WiFi.localIP());
      queueMsg("📦 *Anti-Forgotten Box*\n🟢 Sistem Online\n\nMenu: /status /buka /tare /forcetare");
    }
    return;
  }
  if (wifiWasConnected) { wifiWasConnected = false; Serial.println(F("\n[WIFI] Koneksi terputus.")); }
  if (now - lastWiFiReconnect >= WIFI_RECONNECT_INTERVAL_MS) {
    lastWiFiReconnect = now;
    WiFi.reconnect();
    Serial.print(F("."));
  }
}

void checkHX711() {
  if (hx711Available) return;
  if (scale.is_ready()) {
    hx711Available = true;
    Serial.println(F("\n[HX711] Sensor berat siap."));
    startTare(false, false);
  }
}

// ============ TARE ============
void startTare(bool force, bool notify) {
  if (tareActive) { if (notify) queueMsg("⏳ Tare masih berjalan."); return; }
  if (!hx711Available) { if (notify) queueMsg("⚠️ HX711 belum siap."); return; }
  if (!force && packageInside) {
    if (notify) queueMsg("⚠️ Tare ditolak: masih ada paket. Gunakan /forcetare.");
    return;
  }
  tareActive = true; tareForce = force; tareNotify = notify;
  tareCount = 0; tareSumRaw = 0; tareStarted = millis();
  stableZeroSince = 0;
  Serial.println(force ? F("[TARE] Force tare dimulai.") : F("[TARE] Tare normal dimulai."));
  if (notify) queueMsg("⚖️ Proses tare...");
}

void serviceTare() {
  if (!tareActive) return;
  bool isTimeout = (millis() - tareStarted >= TARE_TIMEOUT_MS);

  if (isTimeout && tareCount >= 4) {
    Serial.print(F("[TARE] Timeout, menggunakan parsial: ")); Serial.println(tareCount);
  } else if (isTimeout) {
    tareActive = false;
    Serial.println(F("[TARE] Gagal: tidak ada sampel."));
    if (tareNotify) queueMsg("❌ Tare gagal. Cek kabel sensor HX711.");
    return;
  } else {
    if (!scale.is_ready()) return;
    long raw = scale.read();
    tareSumRaw += (int64_t)raw;
    tareCount++;
    if (tareCount < TARE_SAMPLES) return;
  }

  long newOffset = (long)(tareSumRaw / tareCount);
  scale.set_offset(newOffset);
  scale.set_scale(CALIBRATION_FACTOR);

  tareActive = false;
  bool wasForce = tareForce;
  bool shouldNotify = tareNotify;
  tareForce = false;
  tareNotify = false;

  packageInside = false;
  lastWeightG = 0.0f;
  confidence = 0.0f;
  stateBaseWeight = 0.0f;
  stateSince = millis();
  stableZeroSince = millis();
  resetSensorState();
  updateLEDs();
  Serial.print(F("[TARE] Selesai. Offset baru: ")); Serial.println(newOffset);
  if (shouldNotify) queueMsg(wasForce ? "⚖️ Force tare berhasil." : "⚖️ Tare berhasil. Berat = 0g.");
}

void resetSensorState() {
  for (uint8_t i = 0; i < STAB_WINDOW; i++) stabWindow[i] = 0.0f;
  stabIdx = 0;
  stabCount = 0;
}

// ============ SENSOR LOGIC ============
void readLoadcell() {
  if (!hx711Available || tareActive || !scale.is_ready()) return;

  float gram = scale.get_units(1);
  if (!isfinite(gram)) return;
  if (gram < 0.0f) gram = 0.0f;
  if (gram < FUZZY_W_ZERO) gram = 0.0f;

  stabWindow[stabIdx] = gram;
  stabIdx = (stabIdx + 1) % STAB_WINDOW;
  if (stabCount < STAB_WINDOW) stabCount++;

  if (fabsf(gram - stateBaseWeight) > 5.0f) {
    stateBaseWeight = gram;
    stateSince = millis();
  }
  unsigned long durationMs = millis() - stateSince;
  float stdDev = computeStdDev();

  confidence = fuzzyEvaluate(gram, stdDev, durationMs);
  lastWeightG = gram;

  bool wantState = packageInside
    ? (confidence > 0.30f || gram > 5.0f)
    : (confidence > FUZZY_CONFIDENCE_THRESHOLD);

  if (wantState != packageInside) {
    packageInside = wantState;
    onPackageChanged();
  }

  if (!packageInside && gram < AUTO_RETARE_THRESHOLD && !tareActive) {
    if (stableZeroSince == 0) stableZeroSince = millis();
    else if (millis() - stableZeroSince >= AUTO_RETARE_MS) {
      stableZeroSince = millis();
      startTare(false, false);
    }
  } else stableZeroSince = 0;
}

void onPackageChanged() {
  if (packageInside) {
    Serial.println(F("[EVENT] PAKET MASUK"));
    packageSince = millis();
    lastReminderTime = millis();
    queueMsg("📦 *Ada paket!*\nSilakan ambil. Kirim /buka untuk membuka kunci.");
  } else {
    Serial.println(F("[EVENT] PAKET DIAMBIL"));
    queueMsg("📭 Paket telah diambil.");
  }
  updateLEDs();
}

// ============ LED & SOLENOID ============
void updateLEDs() {
  // HIJAU = ada paket
  digitalWrite(LED_GREEN, packageInside ? HIGH : LOW);
  // KUNING = pintu bisa dibuka (unlocked)
  digitalWrite(LED_YELLOW, isLocked ? LOW : HIGH);
}

void setLock(bool lock) {
  isLocked = lock;
  digitalWrite(RELAY_PIN, lock ? RELAY_LOCK_LEVEL : RELAY_UNLOCK_LEVEL);
  if (!lock) unlockStart = millis();
  updateLEDs();
}

void handleUnlockPulse() {
  if (!isLocked && millis() - unlockStart >= UNLOCK_PULSE_MS) {
    setLock(true);
    Serial.println(F("[EVENT] Solenoid terkunci kembali (auto-lock)."));
  }
}

void handleReminder() {
  if (packageInside && millis() - lastReminderTime >= REMINDER_TIME_MS) {
    lastReminderTime = millis();
    unsigned long menit = (millis() - packageSince) / 60000UL;
    String message = "⚠️ *PENGINGAT*\nPaket sudah ±";
    message += String(menit);
    message += " menit belum diambil.\nKirim /buka untuk mengambil.";
    queueMsg(message);
  }
}

// ============ TELEGRAM OUTBOX ============
void dropHead() {
  if (outCount == 0) return;
  outbox[outHead] = "";
  outHead = (outHead + 1) % 6;
  outCount--;
}

void queueMsg(const String& message) {
  if (outCount >= 6) { dropHead(); sendRetry = 0; }
  outbox[outTail] = message;
  outTail = (outTail + 1) % 6;
  outCount++;
}

void serviceTelegram() {
  if (WiFi.status() != WL_CONNECTED) return;
  unsigned long now = millis();
  unsigned long pollInterval = packageInside ? TELEGRAM_POLL_ACTIVE_MS : TELEGRAM_POLL_IDLE_MS;

  bool pollDue = (now - lastBotCheck >= pollInterval);
  bool sendDue = (outCount > 0) && ((long)(now - nextSendAt) >= 0);
  if (!pollDue && !sendDue) return;

  if (pollDue && sendDue) {
    if (preferPoll) { checkTelegram(); lastBotCheck = millis(); }
    else { processOutbox(); }
    preferPoll = !preferPoll;
    return;
  }
  if (pollDue) { checkTelegram(); lastBotCheck = millis(); preferPoll = false; return; }
  if (sendDue) { processOutbox(); preferPoll = true; }
}

void processOutbox() {
  if (outCount == 0 || WiFi.status() != WL_CONNECTED) return;
  bool sent = sendTelegramMessageFast(outbox[outHead]);
  if (sent) {
    sendRetry = 0;
    dropHead();
    nextSendAt = millis() + TELEGRAM_SEND_GAP_MS;
    Serial.println(F("[TG] Pesan terkirim ke Telegram."));
  } else {
    nextSendAt = millis() + TELEGRAM_RETRY_MS;
    sendRetry++;
    Serial.println(F("[TG] Gagal kirim, retry..."));
    if (sendRetry >= 3) { sendRetry = 0; dropHead(); }
  }
}

void checkTelegram() {
  int count = bot.getUpdates(bot.last_message_received + 1);
  client.stop();
  if (!updatesFlushed) {
    if (count == 0) updatesFlushed = true;
    return;
  }
  for (int i = 0; i < count; i++) {
    if (bot.messages[i].chat_id != String(CHAT_ID)) continue;
    handleCommand(bot.messages[i].text);
  }
}

void handleCommand(String cmd) {
  cmd.trim();
  cmd.toLowerCase();

  if (cmd == "/status") {
    String message = "📊 *Status*\n";
    message += "Kunci: "; message += isLocked ? "🔒 Terkunci\n" : "🔓 Terbuka\n";
    message += "Paket: "; message += packageInside ? "Ada 📦\n" : "Kosong\n";
    message += "Berat: "; message += String(lastWeightG, 1); message += " g";
    queueMsg(message);
  }
  else if (cmd == "/buka") {
    setLock(false);
    queueMsg("🔓 Kunci dibuka 5 detik. Tarik pintunya.");
  }
  else if (cmd == "/tare") {
    startTare(false, true);
  }
  else if (cmd == "/forcetare") {
    startTare(true, true);
  }
  else {
    // /kunci sengaja dihilangkan dari menu
    queueMsg("📦 *Menu*\n/status - Cek status\n/buka - Buka 5 detik\n/tare - Tare normal\n/forcetare - Tare darurat");
  }
}

// ============ HTTP SENDER ============
bool readHttpLine(String& line, unsigned long deadline) {
  line = "";
  line.reserve(96);
  while ((long)(millis() - deadline) < 0) {
    while (client.available()) {
      int value = client.read();
      if (value < 0) break;
      char c = (char)value;
      if (c == '\n') return true;
      if (c != '\r' && line.length() < 160) line += c;
    }
    if (!client.connected() && !client.available()) return line.length() > 0;
    yield();
  }
  return line.length() > 0;
}

bool sendTelegramMessageFast(const String& message) {
  if (WiFi.status() != WL_CONNECTED) return false;
  if (client.connected()) client.stop();

  StaticJsonDocument<512> requestDoc;
  requestDoc["chat_id"] = CHAT_ID;
  requestDoc["text"] = message;
  requestDoc["parse_mode"] = "Markdown";

  String payload;
  payload.reserve(320);
  serializeJson(requestDoc, payload);

  if (!client.connect("api.telegram.org", 443)) { client.stop(); return false; }

  client.print(F("POST /bot")); client.print(BOT_TOKEN); client.println(F("/sendMessage HTTP/1.1"));
  client.println(F("Host: api.telegram.org"));
  client.println(F("Content-Type: application/json"));
  client.print(F("Content-Length: ")); client.println(payload.length());
  client.println(F("Connection: close"));
  client.println();
  client.print(payload);

  unsigned long deadline = millis() + TELEGRAM_HTTP_TIMEOUT_MS;
  String statusLine;
  if (!readHttpLine(statusLine, deadline)) { client.stop(); return false; }
  if (statusLine.indexOf(" 200 ") < 0) { client.stop(); return false; }

  bool headerFinished = false;
  for (uint8_t i = 0; i < 20; i++) {
    String headerLine;
    if (!readHttpLine(headerLine, deadline)) break;
    if (headerLine.length() == 0) { headerFinished = true; break; }
  }
  if (!headerFinished) { client.stop(); return false; }

  String responseBody;
  responseBody.reserve(320);
  while ((long)(millis() - deadline) < 0) {
    while (client.available()) {
      char c = (char)client.read();
      if (responseBody.length() < 700) responseBody += c;
    }
    if (!client.connected() && !client.available()) break;
    yield();
  }
  client.stop();

  StaticJsonDocument<768> responseDoc;
  DeserializationError error = deserializeJson(responseDoc, responseBody);
  if (error) return false;
  return responseDoc["ok"] | false;
}
