/*
  KAMERA - ESP32-CAM (bagian dari Kotak Paket Cerdas)
  ESP32-CAM tidak lagi membaca QR sendiri. Alurnya:
    1. Kurir menaruh label lalu menekan tombol di ESP32 utama.
    2. ESP32 utama mengirim "SNAP" ke ESP32-CAM lewat satu kabel.
    3. ESP32-CAM memotret dan mengirim foto ke laptop: POST /api/scan
    4. Laptop membaca QR/barcode dan mencocokkan resi. ESP32 utama mengambil
       hasilnya sendiri dari laptop lewat WiFi, jadi tidak ada kabel balik.

  Kabel (GND disatukan, cuma satu arah):
    GPIO14 ESP32-CAM (RX) <- GPIO25 ESP32 utama (TX)

  Board  : "AI Thinker ESP32-CAM"
  Jangan pasang kartu microSD. Pakai catu daya 5V yang kuat (WiFi + kamera boros arus).

  LED merah kecil di belakang board (GPIO33):
    Kedip cepat terus     -> kamera gagal (cek kabel pita / daya 5V)
    Kedip pelan           -> belum tersambung ke WiFi
    Mati                  -> siap
    Nyala                 -> sedang memotret / mengirim ke laptop

  Uji tanpa ESP32 utama: buka http://<ip-esp32cam>/foto di browser untuk melihat
  hasil foto (berguna untuk menyetel fokus lensa dan posisi label).

  Uji lewat Serial Monitor ESP32-CAM (115200 baud):
    c  = potret dan kirim ke laptop (sama seperti tombol ditekan)
    s  = status WiFi, sinyal, alamat server
*/

#include <WiFi.h>
#include <WebServer.h>
#include <HTTPClient.h>
#include "esp_camera.h"

// ================== PENGATURAN ==================
const char* WIFI_SSID  = "yey";
const char* WIFI_PASS  = "12121212";
const char* SERVER_URL = "http://10.42.65.180:5000";   // IP laptop (cek: ip addr) yang menjalankan server

const int FLASH_LEVEL = 60;            // 0-255, kecerahan flash saat memotret (0 = mati)

// Ukuran foto. Makin besar makin detail, tapi makin lama dikirim lewat WiFi:
//   FRAMESIZE_UXGA 1600x1200 | FRAMESIZE_SXGA 1280x1024 | FRAMESIZE_XGA 1024x768
//   FRAMESIZE_SVGA 800x600   | FRAMESIZE_VGA 640x480
const framesize_t FOTO_SIZE    = FRAMESIZE_XGA;   // ~40 KB: cepat dikirim, QR kecil masih terbaca
const int         FOTO_QUALITY = 12;   // 0-63: makin kecil makin tajam tapi file makin besar

// Arah foto. Kamera terbalik (atas-bawah)? Biarkan keduanya true (= putar 180 derajat).
// Kalau hasilnya jadi terbalik kiri-kanan, ubah CERMIN ke false.
const bool BALIK_VERTIKAL = true;
const bool CERMIN         = false;

#define PIN_TX     13   // tidak disambung (ESP32 utama ambil hasil lewat WiFi)
#define PIN_RX     14   // dari GPIO25 ESP32 utama
#define PIN_LED    33   // LED merah onboard, aktif LOW
#define PIN_FLASH   4   // LED flash besar
#define FLASH_CH    7   // kanal LEDC untuk flash (kanal 0 dipakai kamera)

// Pin kamera AI Thinker
#define PWDN_GPIO_NUM  32
#define RESET_GPIO_NUM -1
#define XCLK_GPIO_NUM   0
#define SIOD_GPIO_NUM  26
#define SIOC_GPIO_NUM  27
#define Y9_GPIO_NUM    35
#define Y8_GPIO_NUM    34
#define Y7_GPIO_NUM    39
#define Y6_GPIO_NUM    36
#define Y5_GPIO_NUM    21
#define Y4_GPIO_NUM    19
#define Y3_GPIO_NUM    18
#define Y2_GPIO_NUM     5
#define VSYNC_GPIO_NUM 25
#define HREF_GPIO_NUM  23
#define PCLK_GPIO_NUM  22

WebServer web(80);
bool busy = false;
String lastHasil = "";                        // hasil scan terakhir, untuk /scan
unsigned long lastFotoMs = 0, lastKirimMs = 0, lastKB = 0;

// ================== BANTUAN ==================
void led(bool on) { digitalWrite(PIN_LED, on ? LOW : HIGH); }

void keUtama(const String& line) {            // hanya catatan: ESP32 utama ambil hasil dari laptop
  Serial.println("Hasil: " + line);
}

// Ambil nilai string dari JSON sederhana, mis. jsonStr(body, "result")
String jsonStr(const String& body, const char* key) {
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

// Putuskan lalu sambungkan ulang WiFi. Dipakai kalau laptop tidak bisa dihubungi padahal
// WiFi "terlihat" tersambung (sering terjadi di hotspot HP: koneksi macet tanpa putus).
bool sambungUlang(unsigned long maxMs) {
  Serial.println("[WIFI] Koneksi macet, sambung ulang...");
  WiFi.disconnect();
  delay(100);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  unsigned long t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < maxMs) delay(100);
  bool ok = WiFi.status() == WL_CONNECTED;
  Serial.println(ok ? "[WIFI] Tersambung lagi, IP " + WiFi.localIP().toString() : "[WIFI] Belum tersambung");
  return ok;
}

int postJson(const char* path, const String& json) {
  if (WiFi.status() != WL_CONNECTED) return -1;
  HTTPClient http;
  http.begin(String(SERVER_URL) + path);
  http.addHeader("Content-Type", "application/json");
  http.setTimeout(4000);
  int code = http.POST(json);
  http.end();
  return code;
}

// ================== KAMERA ==================
bool initKamera() {
  camera_config_t c = {};
  c.ledc_channel = LEDC_CHANNEL_0;
  c.ledc_timer   = LEDC_TIMER_0;
  c.pin_d0 = Y2_GPIO_NUM; c.pin_d1 = Y3_GPIO_NUM; c.pin_d2 = Y4_GPIO_NUM; c.pin_d3 = Y5_GPIO_NUM;
  c.pin_d4 = Y6_GPIO_NUM; c.pin_d5 = Y7_GPIO_NUM; c.pin_d6 = Y8_GPIO_NUM; c.pin_d7 = Y9_GPIO_NUM;
  c.pin_xclk = XCLK_GPIO_NUM; c.pin_pclk = PCLK_GPIO_NUM;
  c.pin_vsync = VSYNC_GPIO_NUM; c.pin_href = HREF_GPIO_NUM;
  c.pin_sccb_sda = SIOD_GPIO_NUM; c.pin_sccb_scl = SIOC_GPIO_NUM;
  c.pin_pwdn = PWDN_GPIO_NUM; c.pin_reset = RESET_GPIO_NUM;
  c.xclk_freq_hz = 10000000;                  // 10 MHz: lebih sedikit gangguan ke WiFi
  c.pixel_format = PIXFORMAT_JPEG;
  c.frame_size   = FOTO_SIZE;
  c.jpeg_quality = FOTO_QUALITY;
  c.fb_count     = 1;                         // 1 buffer: kamera berhenti saat foto dikirim,
                                              // jadi WiFi tidak berebut memori PSRAM (pengiriman stabil)
  c.fb_location  = CAMERA_FB_IN_PSRAM;
  c.grab_mode    = CAMERA_GRAB_LATEST;        // selalu ambil frame terbaru

  if (!psramFound()) { Serial.println("ERROR: PSRAM tidak ada"); return false; }
  if (esp_camera_init(&c) != ESP_OK) { Serial.println("ERROR: kamera gagal init"); return false; }

  sensor_t* s = esp_camera_sensor_get();
  s->set_vflip(s, BALIK_VERTIKAL);
  s->set_hmirror(s, CERMIN);
  s->set_contrast(s, 1);
  s->set_sharpness(s, 2);
  return true;
}

// Nyalakan flash, buang 2 frame agar pencahayaan menyesuaikan, lalu ambil foto
camera_fb_t* potret() {
  ledcWrite(PIN_FLASH, FLASH_LEVEL);
  delay(150);                                 // beri waktu pencahayaan menyesuaikan
  camera_fb_t* fb = esp_camera_fb_get();      // buang 1 frame lama
  if (fb) esp_camera_fb_return(fb);
  fb = esp_camera_fb_get();
  ledcWrite(PIN_FLASH, 0);
  return fb;
}

// ================== SCAN ==================
void scan() {
  if (busy) return;
  busy = true;
  led(true);
  unsigned long t0 = millis();

  Serial.println("Memotret...");
  camera_fb_t* fb = potret();
  if (!fb) {
    Serial.println("Gagal memotret (kamera tidak memberi gambar)");
    keUtama("#ERR");
    led(false); busy = false;
    return;
  }
  unsigned long tFoto = millis() - t0;
  lastFotoMs = tFoto; lastKB = fb->len / 1024; lastKirimMs = 0;
  Serial.printf("Foto %u KB (%ux%u) dalam %lu ms, kirim ke laptop...\n",
                fb->len / 1024, fb->width, fb->height, tFoto);

  String result = "", code = "";
  for (int coba = 1; coba <= 2 && result == ""; coba++) {   // ulangi kalau WiFi sempat putus
    if (WiFi.status() != WL_CONNECTED) {
      Serial.println("WiFi belum tersambung, tunggu...");
      delay(1000);
      continue;
    }
    HTTPClient http;
    http.begin(String(SERVER_URL) + "/api/scan");
    http.addHeader("Content-Type", "image/jpeg");
    http.setConnectTimeout(5000);
    http.setTimeout(15000);
    unsigned long tKirim = millis();
    int status = http.POST(fb->buf, fb->len);
    tKirim = millis() - tKirim;
    lastKirimMs += tKirim;
    if (status == 200) {
      Serial.printf("Terkirim dalam %lu ms (%lu KB/s, sinyal %d dBm)\n",
                    tKirim, fb->len / max(1UL, tKirim), WiFi.RSSI());
      String body = http.getString();
      result = jsonStr(body, "result");
      code = jsonStr(body, "code");
    } else {
      Serial.printf("Kirim ke-%d gagal, server menjawab %d (sinyal %d dBm)\n", coba, status, WiFi.RSSI());
      if (status < 0 && coba < 2) sambungUlang(8000);   // tidak bisa terhubung: sambung ulang WiFi
      else delay(500);
    }
    http.end();
  }
  esp_camera_fb_return(fb);

  lastHasil = result.length() ? result : "error";
  if (result == "open")        keUtama("#OPEN " + code);
  else if (result == "reject") keUtama("#REJECT " + code);
  else if (result == "none")   keUtama("#NONE");
  else                         keUtama("#ERR");

  Serial.printf("Selesai dalam %lu ms\n", millis() - t0);
  led(false);
  busy = false;
}

// ================== PERINTAH DARI ESP32 UTAMA ==================
void prosesBaris(String line) {
  line.trim();
  if (!line.length()) return;
  Serial.println("<- utama: " + line);
  if (line == "SNAP") scan();
  else if (line == "PING") {                    // uji kabel: lapor ke dashboard lewat WiFi
    int code = postJson("/api/event", "{\"jenis\":\"ping\"}");
    Serial.printf("PING diterima lewat kabel, lapor ke laptop -> %d\n", code);
  }
}

void bacaUtama() {
  static String buf = "";
  while (Serial1.available()) {
    char c = Serial1.read();
    if (c == '\r' || c == '\n') { prosesBaris(buf); buf = ""; }
    else if (buf.length() < 64) buf += c;
  }
}

// ================== WEB (dipanggil laptop) ==================
void handleScan() {                           // sama seperti tombol, untuk uji dari laptop
  if (busy) { web.send(503, "text/plain", "sedang memotret"); return; }
  unsigned long t0 = millis();
  scan();
  String j = "{\"hasil\":\"" + lastHasil + "\",\"foto_ms\":" + String(lastFotoMs) +
             ",\"kirim_ms\":" + String(lastKirimMs) + ",\"kb\":" + String(lastKB) +
             ",\"total_ms\":" + String(millis() - t0) + ",\"sinyal_dbm\":" + String(WiFi.RSSI()) + "}";
  web.send(200, "application/json", j);
}

void handleFoto() {                           // foto uji, tanpa mengirim ke laptop
  if (busy) { web.send(503, "text/plain", "sedang memotret"); return; }
  camera_fb_t* fb = potret();
  if (!fb) { web.send(500, "text/plain", "gagal memotret"); return; }
  web.sendHeader("Cache-Control", "no-store");
  web.send_P(200, "image/jpeg", (const char*)fb->buf, fb->len);
  esp_camera_fb_return(fb);
}

// ================== WIFI ==================
void sapaLaptop() {
  static unsigned long last = 0;
  static bool connectedBefore = false;
  bool conn = WiFi.status() == WL_CONNECTED;
  if (conn && !connectedBefore) {
    Serial.println("WiFi tersambung, IP ESP32-CAM: " + WiFi.localIP().toString() +
                   ", sinyal " + String(WiFi.RSSI()) + " dBm (bagus > -67, lemah < -75)");
    last = 0;                                 // langsung sapa laptop
  }
  connectedBefore = conn;
  if (!conn) { led((millis() / 500) % 2); return; }   // kedip pelan: belum ada WiFi
  if (!busy) led(false);
  static int gagal = 0;
  unsigned long jeda = gagal ? 10000 : 30000;  // setelah gagal, coba lagi lebih cepat
  if (last && millis() - last < jeda) return;
  last = millis();
  int code = postJson("/api/hello", "{\"ip\":\"" + WiFi.localIP().toString() + "\"}");
  if (code == 200) { gagal = 0; return; }
  gagal++;
  Serial.printf("Laptop tidak menjawab (%d), sinyal %d dBm. Cek SERVER_URL & server sudah jalan.\n", code, WiFi.RSSI());
  if (code < 0 && gagal >= 2) {                // 2x berturut-turut tidak bisa terhubung
    gagal = 0;
    WiFi.disconnect();                         // sambung ulang tanpa menahan loop
    WiFi.begin(WIFI_SSID, WIFI_PASS);
    Serial.println("[WIFI] Koneksi macet, sambung ulang...");
  }
}

// ================== SETUP & LOOP ==================
void setup() {
  pinMode(PIN_LED, OUTPUT);
  led(false);
  Serial.begin(115200);
  Serial1.begin(9600, SERIAL_8N1, PIN_RX, PIN_TX);

  if (!initKamera()) {
    while (true) { led(true); delay(100); led(false); delay(100); }
  }
  ledcAttachChannel(PIN_FLASH, 5000, 8, FLASH_CH);
  ledcWrite(PIN_FLASH, 0);

  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  Serial.println("Menyambung ke WiFi " + String(WIFI_SSID) + "...");

  web.on("/foto", HTTP_GET, handleFoto);
  web.on("/scan", HTTP_POST, handleScan);
  web.begin();
  Serial.println("Kamera siap");
}

// ================== PERINTAH SERIAL (untuk uji) ==================
void bacaSerial() {
  if (!Serial.available()) return;
  String cmd = Serial.readStringUntil('\n');
  cmd.trim();
  cmd.toLowerCase();
  if (!cmd.length()) return;

  if (cmd == "c") {
    Serial.println("[UJI] Potret dari Serial Monitor");
    scan();
  } else if (cmd == "s") {
    bool conn = WiFi.status() == WL_CONNECTED;
    Serial.println(String("WiFi   : ") + WIFI_SSID + (conn ? " (tersambung)" : " (BELUM tersambung)"));
    if (conn) {
      Serial.println("IP     : " + WiFi.localIP().toString());
      Serial.println("Sinyal : " + String(WiFi.RSSI()) + " dBm (bagus > -67, lemah < -75)");
    }
    Serial.println(String("Server : ") + SERVER_URL);
    Serial.printf("PSRAM  : %u byte bebas\n", ESP.getFreePsram());
  } else {
    Serial.println("Perintah: c = potret & kirim | s = status");
  }
}

void loop() {
  bacaSerial();
  bacaUtama();
  web.handleClient();
  sapaLaptop();
}
