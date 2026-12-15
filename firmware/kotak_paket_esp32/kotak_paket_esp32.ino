/*
  KOTAK PAKET CERDAS - ESP32 UTAMA
  ------------------------------------------------------------------
  Alur:
    1. Kurir menaruh label resi di depan kamera lalu menekan TOMBOL.
    2. ESP32 mengirim "SNAP" ke ESP32-CAM lewat SATU kabel (GPIO25 -> GPIO14 CAM).
       ESP32-CAM memotret dan mengirim foto ke laptop. Laptop membaca QR/barcode
       dan mencocokkan dengan daftar resi (diatur lewat website di laptop).
    3. ESP32 ini mengambil hasilnya langsung dari laptop lewat WiFi (GET /api/box,
       tiap 1 dtk, tiap 0,3 dtk saat menunggu foto):
         open    -> relay menyalakan solenoid, pintu bisa dibuka
         reject  -> resi tidak terdaftar / sudah dipakai
         none    -> tidak ada QR/barcode terbaca di foto
       Tombol "Buka pintu" di website juga sampai lewat /api/box.
    4. Pintu dibuka -> LED hijau menyala, OLED memberi petunjuk ke kurir.
    5. Pintu ditutup -> solenoid mengunci sendiri (mekanis), LED merah menyala.
    Kejadian pintu dikirim ke laptop lewat WiFi: POST /api/event.

  Jaringan berjalan di task terpisah (core 0), jadi kunci, sensor pintu, tombol
  dan OLED tetap lancar walaupun WiFi/laptop lambat.

  Pin:
    Relay (solenoid)  : GPIO13
    Sensor MC-38      : GPIO12 dan GND
    Tombol kurir      : GPIO27 dan GND
    OLED SDA / SCL    : GPIO21 / GPIO22
    LED merah         : GPIO32 (pintu terkunci)
    LED hijau         : GPIO33 (pintu terbuka)
    Ke ESP32-CAM      : GPIO25 ESP32 -> GPIO14 ESP32-CAM   (GND disatukan)

  Uji lewat Serial Monitor (115200 baud):
    foto     = sama seperti menekan tombol
    ping     = uji kabel: ESP32-CAM melapor ke dashboard ("Uji kabel")
    buka     = buka kunci tanpa scan
    status   = status pintu, WiFi dan server

  Library: Adafruit SSD1306, Adafruit GFX (Library Manager)
  Board  : "ESP32 Dev Module"
*/

#include <Wire.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>

// ================== WIFI & SERVER (samakan dengan sketch ESP32-CAM) ==================
const char* WIFI_SSID  = "yey";
const char* WIFI_PASS  = "12121212";
const char* SERVER_URL = "http://10.42.65.180:5000";   // alamat yang dicetak app.py saat start

// ================== PIN ==================
#define PIN_RELAY     13
#define PIN_DOOR      12   // MC-38 ke GND. Jangan beri pull-up eksternal (GPIO12 pin boot)
#define PIN_BUTTON    27   // tombol ke GND
#define PIN_LED_RED   32
#define PIN_LED_GREEN 33
#define PIN_CAM_TX    25   // ke GPIO14 ESP32-CAM
#define PIN_CAM_RX    26   // tidak disambung, hanya pelengkap Serial2

#define RELAY_ACTIVE_HIGH  true   // ubah ke false kalau relay aktif saat ESP32 baru menyala
#define DOOR_CLOSED_LEVEL  LOW    // MC-38: magnet menempel = LOW. Ubah ke HIGH kalau terbalik

// ================== PENGATURAN ==================
const unsigned long UNLOCK_MAX_MS     = 8000;   // batas solenoid aktif kalau pintu tidak dibuka
const unsigned long UNLOCK_AFTER_OPEN = 500;    // solenoid dimatikan 0,5 dtk setelah pintu terbuka
const unsigned long REMIND_MS         = 20000;  // ingatkan kurir kalau pintu terbuka > 20 dtk
const unsigned long MSG_SHOW_MS       = 3000;   // lama pesan sementara di OLED
const unsigned long CAM_TIMEOUT_MS    = 35000;  // batas menunggu hasil foto dari laptop
const unsigned long POLL_IDLE_MS      = 1000;   // tanya laptop tiap 1 dtk
const unsigned long POLL_WAIT_MS      = 300;    // lebih sering saat menunggu hasil foto

// ================== OBJEK & STATE ==================
Adafruit_SSD1306 display(128, 64, &Wire, -1);
bool oledOk = false;

enum State { LOCKED, UNLOCKING, OPEN };
State state = LOCKED;

bool doorOpen = false;
bool authorized = false;
unsigned long unlockStart = 0, openSeenAt = 0, doorOpenedAt = 0, msgUntil = 0, lastRemind = 0;
bool openSeen = false;

volatile bool waitingCam = false; // sedang menunggu hasil foto (dibaca juga oleh task jaringan)
unsigned long snapAt = 0;

// Dipakai bersama loop() dan task jaringan
volatile bool wifiOk = false, serverOk = false;
struct Hasil { char hasil[10]; char code[48]; };   // hasil: open | reject | none | manual
QueueHandle_t hasilQ;                               // task jaringan -> loop()
QueueHandle_t eventQ;                               // loop() -> task jaringan (char[24])

// ================== OLED ==================
void oled(const String& l1, const String& big, const String& l3 = "", const String& l4 = "") {
  if (!oledOk) return;
  display.clearDisplay();
  display.setTextColor(SSD1306_WHITE);
  display.setTextSize(1); display.setCursor(0, 0);  display.println(l1);
  display.setTextSize(2); display.setCursor(0, 16); display.println(big);
  display.setTextSize(1); display.setCursor(0, 42); display.println(l3);
  display.setCursor(0, 54); display.println(l4);
  display.display();
}

void oledIdle() {
  oled("KOTAK PAKET", "TARUH QR", "Taruh label resi,",
       serverOk ? "lalu tekan tombol" : (wifiOk ? "(laptop offline)" : "(WiFi belum ada)"));
  msgUntil = 0;
}

void oledMsg(const String& l1, const String& big, const String& l3 = "", const String& l4 = "") {
  oled(l1, big, l3, l4);
  msgUntil = millis() + MSG_SHOW_MS;
}

// ================== LED & RELAY ==================
void setRelay(bool on) { digitalWrite(PIN_RELAY, (on == RELAY_ACTIVE_HIGH) ? HIGH : LOW); }

void updateLeds() {
  if (state == OPEN) {                      // pintu terbuka: hijau
    digitalWrite(PIN_LED_GREEN, HIGH); digitalWrite(PIN_LED_RED, LOW);
  } else if (state == UNLOCKING) {          // kunci lepas, menunggu pintu dibuka: hijau berkedip
    digitalWrite(PIN_LED_GREEN, (millis() / 250) % 2); digitalWrite(PIN_LED_RED, LOW);
  } else if (waitingCam) {                  // sedang memproses foto: merah berkedip
    digitalWrite(PIN_LED_GREEN, LOW); digitalWrite(PIN_LED_RED, (millis() / 150) % 2);
  } else {                                  // terkunci: merah
    digitalWrite(PIN_LED_GREEN, LOW); digitalWrite(PIN_LED_RED, HIGH);
  }
}

void blinkRed(int times) {
  for (int i = 0; i < times; i++) {
    digitalWrite(PIN_LED_RED, LOW);  delay(120);
    digitalWrite(PIN_LED_RED, HIGH); delay(120);
  }
}

// ================== KE ESP32-CAM (1 kabel) & KE LAPTOP (WiFi) ==================
void keKamera(const char* line) {
  Serial2.print(line);
  Serial2.print("\r\n");
}

void kirimEvent(const char* jenis) {        // dikirim oleh task jaringan
  char buf[24];
  strlcpy(buf, jenis, sizeof(buf));
  xQueueSend(eventQ, buf, 0);
}

// ================== KUNCI ==================
void bukaKunci(const String& alasan) {
  if (state != LOCKED || doorOpen) return;
  setRelay(true);
  state = UNLOCKING;
  unlockStart = millis();
  openSeen = false;
  authorized = true;
  oled("AKSES DITERIMA", "BUKA", "Silakan buka pintu", "dan masukkan paket");
  Serial.println("[KUNCI] Dibuka: " + alasan);
}

void handleLock() {
  if (state != UNLOCKING) return;
  unsigned long now = millis();
  if (doorOpen && !openSeen) { openSeen = true; openSeenAt = now; }
  if (openSeen && now - openSeenAt >= UNLOCK_AFTER_OPEN) {
    setRelay(false);                        // grendel siap mengunci lagi saat pintu ditutup
    state = OPEN;
  } else if (!openSeen && now - unlockStart >= UNLOCK_MAX_MS) {
    setRelay(false);
    state = LOCKED;
    authorized = false;
    oledMsg("WAKTU HABIS", "TERKUNCI", "Pintu tidak dibuka.", "Hubungi pemilik");
    Serial.println("[KUNCI] Pintu tidak dibuka, terkunci lagi");
    kirimEvent("timeout");
  }
}

// ================== SENSOR PINTU ==================
void checkDoor() {
  static bool lastRaw = false;
  static unsigned long lastChange = 0;
  bool raw = (digitalRead(PIN_DOOR) != DOOR_CLOSED_LEVEL);   // true = terbuka
  unsigned long now = millis();
  if (raw != lastRaw) { lastRaw = raw; lastChange = now; }
  if (now - lastChange < 50 || raw == doorOpen) return;      // debounce 50 ms

  doorOpen = raw;
  if (doorOpen) {
    doorOpenedAt = now;
    lastRemind = now;
    if (state != UNLOCKING) state = OPEN;
    if (authorized) {
      oled("PINTU TERBUKA", "TARUH", "Masukkan paket,", "lalu tutup pintu");
      kirimEvent("door_open");
    } else {
      oled("PERINGATAN", "TANPA IZIN", "Pintu dibuka tanpa", "scan resi");
      Serial.println("[PINTU] Terbuka tanpa scan resi!");
      kirimEvent("forced_open");
    }
    Serial.println("[PINTU] Terbuka");
  } else {
    if (state == UNLOCKING) setRelay(false);
    state = LOCKED;
    authorized = false;
    oledMsg("TERIMA KASIH", "TERKUNCI", "Paket aman.", "");
    Serial.println("[PINTU] Tertutup dan terkunci");
    kirimEvent("door_closed");
  }
}

void remindDoor() {
  if (state != OPEN || !doorOpen) return;
  unsigned long now = millis();
  if (now - doorOpenedAt > REMIND_MS && now - lastRemind > 5000) {
    lastRemind = now;
    oled("PINTU MASIH TERBUKA", "TUTUP!", "Dorong pintu", "sampai bunyi klik");
    Serial.println("[PINTU] Masih terbuka, mengingatkan kurir");
  }
}

// ================== TOMBOL & FOTO ==================
void mintaFoto() {
  if (waitingCam) return;
  if (state != LOCKED || doorOpen) {
    oledMsg("PINTU", "TERBUKA", "Tutup pintu dulu", "");
    return;
  }
  if (!serverOk) {                          // hasil tidak akan bisa diambil, jangan buat kurir menunggu
    oledMsg("SERVER", "OFFLINE", wifiOk ? "Laptop tidak" : "WiFi belum", wifiOk ? "merespon" : "tersambung");
    blinkRed(2);
    Serial.println("[FOTO] Batal: laptop/WiFi tidak terhubung");
    return;
  }
  keKamera("SNAP");
  waitingCam = true;
  snapAt = millis();
  oled("MEMOTRET...", "TUNGGU", "Tahan label diam", "di depan kamera");
  Serial.println("[FOTO] Minta foto ke ESP32-CAM");
}

void checkButton() {
  static bool lastRaw = HIGH, stable = HIGH;
  static unsigned long lastChange = 0;
  bool raw = digitalRead(PIN_BUTTON);
  unsigned long now = millis();
  if (raw != lastRaw) { lastRaw = raw; lastChange = now; }
  if (now - lastChange < 30 || raw == stable) return;        // debounce 30 ms
  stable = raw;
  if (stable == LOW) mintaFoto();                             // ditekan
}

void checkCamTimeout() {
  if (waitingCam && millis() - snapAt > CAM_TIMEOUT_MS) {
    waitingCam = false;
    oledMsg("GAGAL", "ULANGI", "Kamera tidak", "mengirim foto");
    Serial.println("[FOTO] Tidak ada hasil: cek kabel GPIO25 -> CAM GPIO14 dan WiFi ESP32-CAM");
  }
}

// Hasil dari task jaringan: open | reject | none | manual
void cekHasil() {
  Hasil r;
  while (xQueueReceive(hasilQ, &r, 0) == pdTRUE) {
    String hasil = r.hasil, code = r.code;
    if (hasil == "manual") {
      Serial.println("[WEB] Buka pintu dari website");
      bukaKunci("website");
      continue;
    }
    Serial.println("[HASIL] " + hasil + " " + code +
                   (waitingCam ? " (" + String(millis() - snapAt) + " ms setelah tombol)" : ""));
    waitingCam = false;
    if (hasil == "open") {
      bukaKunci("resi " + code);
    } else if (hasil == "reject") {
      oledMsg("RESI TIDAK", "DITOLAK", "Tidak terdaftar /", code.substring(0, 21));
      blinkRed(3);
    } else if (hasil == "none") {
      oledMsg("TIDAK TERBACA", "ULANGI", "Rapikan label,", "tekan tombol lagi");
      blinkRed(2);
    }
  }
}

// ================== TASK JARINGAN (core 0) ==================
String jsonStr(const String& body, const char* key) {      // nilai string dari JSON datar
  String k = String("\"") + key + "\"";
  int i = body.indexOf(k);
  if (i < 0) return "";
  i = body.indexOf(':', i + k.length());
  if (i < 0) return "";
  i = body.indexOf('"', i);
  if (i < 0) return "";
  int j = body.indexOf('"', i + 1);
  return j < 0 ? "" : body.substring(i + 1, j);
}

long jsonInt(const String& body, const char* key) {         // nilai angka dari JSON datar
  String k = String("\"") + key + "\"";
  int i = body.indexOf(k);
  if (i < 0) return -1;
  i = body.indexOf(':', i + k.length());
  return i < 0 ? -1 : body.substring(i + 1).toInt();
}

void kirimSemuaEvent() {
  char ev[24];
  while (xQueueReceive(eventQ, ev, 0) == pdTRUE) {
    HTTPClient http;
    http.begin(String(SERVER_URL) + "/api/event");
    http.addHeader("Content-Type", "application/json");
    http.setConnectTimeout(3000);
    http.setTimeout(3000);
    int code = http.POST(String("{\"jenis\":\"") + ev + "\"}");
    http.end();
    Serial.printf("[EVENT] %s -> %d\n", ev, code);
  }
}

void netTask(void*) {
  long lastId = -1;              // id scan terakhir yang sudah diproses (-1 = belum tahu)
  int gagal = 0;
  unsigned long lastPoll = 0;
  bool wasConn = false;

  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASS);

  for (;;) {
    bool conn = WiFi.status() == WL_CONNECTED;
    if (conn != wasConn) {
      wasConn = conn;
      Serial.println(conn ? "[WIFI] Tersambung, IP " + WiFi.localIP().toString() : "[WIFI] Terputus");
    }
    wifiOk = conn;
    if (!conn) { serverOk = false; vTaskDelay(pdMS_TO_TICKS(300)); continue; }

    kirimSemuaEvent();

    unsigned long jeda = waitingCam ? POLL_WAIT_MS : POLL_IDLE_MS;
    if (millis() - lastPoll < jeda) { vTaskDelay(pdMS_TO_TICKS(20)); continue; }
    lastPoll = millis();

    HTTPClient http;
    http.begin(String(SERVER_URL) + "/api/box?last=" + String(lastId));
    http.setConnectTimeout(3000);
    http.setTimeout(3000);
    int code = http.GET();
    if (code == 200) {
      String body = http.getString();
      if (!serverOk) Serial.println("[SERVER] Laptop terhubung");
      serverOk = true;
      gagal = 0;
      long id = jsonInt(body, "last_id");
      String hasil = jsonStr(body, "hasil");
      if (lastId < 0) lastId = id;                     // pertama kali: abaikan scan lama
      else if (hasil.length()) {
        lastId = id;
        Hasil r;
        strlcpy(r.hasil, hasil.c_str(), sizeof(r.hasil));
        strlcpy(r.code, jsonStr(body, "code").c_str(), sizeof(r.code));
        xQueueSend(hasilQ, &r, 0);
      }
      if (jsonInt(body, "open") == 1) {
        Hasil r = {"manual", ""};
        xQueueSend(hasilQ, &r, 0);
      }
    } else {
      if (serverOk) Serial.printf("[SERVER] Laptop tidak menjawab (%d)\n", code);
      serverOk = false;
      if (code < 0 && ++gagal >= 3) {                  // koneksi macet: sambung ulang WiFi
        gagal = 0;
        Serial.println("[WIFI] Koneksi macet, sambung ulang...");
        WiFi.disconnect();
        WiFi.begin(WIFI_SSID, WIFI_PASS);
      }
    }
    http.end();
  }
}

// ================== PERINTAH SERIAL (untuk uji) ==================
void bacaSerial() {
  if (!Serial.available()) return;
  String cmd = Serial.readStringUntil('\n');
  cmd.trim();
  cmd.toLowerCase();
  if (!cmd.length()) return;

  if (cmd == "foto") mintaFoto();
  else if (cmd == "ping") {
    keKamera("PING");
    Serial.println("[KABEL] PING dikirim. Kalau kabel benar, dashboard menampilkan 'Uji kabel: kamera menerima PING'");
  }
  else if (cmd == "buka") bukaKunci("perintah serial");
  else if (cmd == "status") {
    Serial.println(String("Pintu: ") + (doorOpen ? "TERBUKA" : "tertutup") +
                   ", status: " + (state == LOCKED ? "TERKUNCI" : state == UNLOCKING ? "MEMBUKA" : "TERBUKA") +
                   (waitingCam ? ", menunggu foto" : ""));
    Serial.println(String("WiFi  : ") + WIFI_SSID + (wifiOk ? " (tersambung, IP " + WiFi.localIP().toString() +
                   ", sinyal " + String(WiFi.RSSI()) + " dBm)" : " (BELUM tersambung)"));
    Serial.println(String("Server: ") + SERVER_URL + (serverOk ? " (terhubung)" : " (TIDAK terhubung)"));
  }
  else Serial.println("Perintah: foto | ping | buka | status");
}

// ================== SETUP & LOOP ==================
void setup() {
  pinMode(PIN_RELAY, OUTPUT);
  setRelay(false);                          // pastikan terkunci saat menyala
  Serial.begin(115200);
  pinMode(PIN_DOOR, INPUT_PULLUP);
  pinMode(PIN_BUTTON, INPUT_PULLUP);
  pinMode(PIN_LED_RED, OUTPUT);
  pinMode(PIN_LED_GREEN, OUTPUT);

  Serial2.begin(9600, SERIAL_8N1, PIN_CAM_RX, PIN_CAM_TX);

  Wire.begin(21, 22);
  oledOk = display.begin(SSD1306_SWITCHCAPVCC, 0x3C);
  if (!oledOk) Serial.println("OLED tidak terdeteksi (cek kabel / alamat 0x3C)");

  hasilQ = xQueueCreate(5, sizeof(Hasil));
  eventQ = xQueueCreate(10, 24);
  xTaskCreatePinnedToCore(netTask, "net", 8192, nullptr, 1, nullptr, 0);

  delay(100);
  doorOpen = (digitalRead(PIN_DOOR) != DOOR_CLOSED_LEVEL);
  state = doorOpen ? OPEN : LOCKED;
  oledIdle();
  Serial.println("Kotak paket siap. Tekan tombol atau ketik 'foto' untuk uji.");
}

void loop() {
  bacaSerial();
  cekHasil();
  checkButton();
  checkCamTimeout();
  checkDoor();
  handleLock();
  remindDoor();
  updateLeds();

  bool idle = state == LOCKED && !waitingCam && !doorOpen;
  static bool lastServerOk = false;
  if (serverOk != lastServerOk) {           // status laptop berubah: perbarui layar diam
    lastServerOk = serverOk;
    if (idle && !msgUntil) oledIdle();
  }
  if (msgUntil && millis() > msgUntil && idle) oledIdle();
}
