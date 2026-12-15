# Kotak Paket Cerdas (Smart Package Box)

A package box that opens only for registered deliveries. The courier places the shipping label
in front of the camera and presses a button. The box takes a photo, the laptop reads the QR code or
barcode, and if the tracking number (resi) is registered, the door unlocks.

```
Courier presses button
      │
      ▼
Main ESP32 ──"SNAP" (1 wire)──► ESP32-CAM ──photo (WiFi)──► Laptop server
                                                              │ reads QR / barcode
                                                              │ checks resi list
Main ESP32 ◄──────────── result (WiFi, asks every second) ────┘
      │
      ├─ open   → solenoid unlocks, courier puts package in, closes door
      ├─ reject → "RESI TIDAK DITOLAK"
      └─ none   → "TIDAK TERBACA" (place the label again, press again)
```

You manage the resi list from a website on the laptop.

---

## 1. Components and wiring

| Component | Connected to |
|---|---|
| Relay (solenoid lock) | Main ESP32 GPIO13 |
| MC-38 door sensor | Main ESP32 GPIO12 and GND |
| Courier button | Main ESP32 GPIO27 and GND |
| OLED SDA / SCL | Main ESP32 GPIO21 / GPIO22 |
| Red LED (locked) | Main ESP32 GPIO32 |
| Green LED (open) | Main ESP32 GPIO33 |
| ESP32-CAM GPIO14 (RX) | Main ESP32 GPIO25 (TX): the only wire between the boards |
| GND | GND of both boards must be connected |

Only **one signal wire** goes between the boards, from the main ESP32 to the ESP32-CAM (the photo
command). Both boards connect to WiFi; results, door events and "Buka pintu" travel over WiFi.

Notes:
- Do **not** insert a microSD card in the ESP32-CAM.
- Power the ESP32-CAM from a strong 5V supply (2A adapter, short cable). WiFi + camera draw a lot of
  current; a weak supply makes it reboot (`Brownout detector was triggered` in Serial Monitor).

---

## 2. Run the laptop server

Requirements: [uv](https://docs.astral.sh/uv/) (Python is installed by uv automatically).

```bash
cd server
uv run app.py
```

The server finds the laptop's WiFi address by itself and prints it:

```
  Website      : http://192.168.1.100:5000
  SERVER_URL   : "http://192.168.1.100:5000"   <- harus sama dengan di sketch ESP32-CAM
```

- Open the **Website** address in the browser (on the laptop or any phone on the same WiFi).
  `localhost` does not work; the server only listens on the WiFi address.
- The **SERVER_URL** line must match the one in the ESP32-CAM sketch.
- The laptop and the ESP32-CAM must be on the **same WiFi**.
- If the laptop joins another WiFi or gets a new address, restart the server, then update
  `WIFI_SSID`, `WIFI_PASS` and `SERVER_URL` in the ESP32-CAM sketch and upload it again.
- If it says the laptop isn't connected to WiFi, connect first and run it again.

### Website

- **Dashboard** (`/`)
  - Box status: online/offline, ESP32-CAM IP, door state
  - **Buka pintu**: unlock the door remotely
  - Latest scans: photo (click to enlarge), decoded text, result
  - Door events: opened, closed, opened without scan
- **Resi** (`/resi`)
  - Add a tracking number (with optional note)
  - Delete a tracking number
  - Each resi opens the door **once**; afterwards its status becomes `terpakai` (used)

A QR/barcode matches when its content equals the resi, or contains the resi
(for resi of 8+ characters, e.g. a tracking URL that includes the number).

### Data

Everything is stored in `server/data/`:
- `kotak_paket.db`: resi list, scan history, door events (SQLite)
- `scans/`: every photo taken by the box

Delete the `data/` folder to start fresh.

### Test without hardware

```bash
cd server
uv run test_server.py
```

It creates fake photos with QR codes and barcodes, sends them to the server, and checks the results.
It uses a temporary database, so your real data is not touched.

---

## 3. Upload the firmware

Use Arduino IDE with the ESP32 board package installed.
Libraries (Library Manager): **Adafruit SSD1306**, **Adafruit GFX**.

### ESP32-CAM: `firmware/kotak_paket_esp32cam/`

1. Open `kotak_paket_esp32cam.ino` and edit the settings at the top:
   ```cpp
   const char* WIFI_SSID  = "yey";
   const char* WIFI_PASS  = "12121212";
   const char* SERVER_URL = "http://10.42.65.180:5000";   // your laptop IP
   const int FLASH_LEVEL  = 60;                           // flash brightness 0-255
   ```
2. Board: **AI Thinker ESP32-CAM**.
3. Upload (with an FTDI adapter: connect IO0 to GND while uploading, remove it afterwards, press RESET).
4. Open Serial Monitor at 115200. You should see `WiFi tersambung, IP ESP32-CAM: ...`.
   Within a few seconds the dashboard shows the box as **Online**.

ESP32-CAM red LED (back of the board):

| LED | Meaning |
|---|---|
| Fast blinking, never stops | Camera failed (ribbon cable / 5V power) |
| Slow blinking | Not connected to WiFi |
| Off | Ready |
| On | Taking a photo / sending to laptop |

### Main ESP32: `firmware/kotak_paket_esp32/`

1. Open `kotak_paket_esp32.ino` and set the **same** WiFi and server as the ESP32-CAM:
   ```cpp
   const char* WIFI_SSID  = "yey";
   const char* WIFI_PASS  = "12121212";
   const char* SERVER_URL = "http://10.42.65.180:5000";
   ```
2. Board: **ESP32 Dev Module**.
3. Upload `kotak_paket_esp32.ino`.
4. Serial Monitor shows `[WIFI] Tersambung` and `[SERVER] Laptop terhubung`. On the dashboard,
   "ESP32 utama" turns green.
5. If needed, adjust at the top:
   ```cpp
   #define RELAY_ACTIVE_HIGH  true   // false if the relay turns on right at power-up
   #define DOOR_CLOSED_LEVEL  LOW    // HIGH if door open/closed is reversed
   ```

---

## 4. How to use

### Owner
1. Start the server on the laptop (`uv run app.py`).
2. When you order something, add its tracking number on the **Resi** page.
3. Watch deliveries on the **Dashboard**. Use **Buka pintu** if you need to open the box remotely.

### Courier (instructions shown on the OLED)
1. OLED shows **TARUH QR**: place the shipping label in front of the camera.
2. Press the button. OLED shows **TUNGGU**; hold the label still.
3. Result:

| OLED | Meaning | What to do |
|---|---|---|
| **BUKA** | Resi accepted | Open door, put package in |
| **TARUH** | Door is open | Put the package in, close the door |
| **TERKUNCI** / "Paket aman" | Door closed and locked | Done |
| **DITOLAK** | Resi not registered or already used | Contact the owner |
| **ULANGI** (TIDAK TERBACA) | No QR/barcode found in the photo | Straighten the label, press again |
| **OFFLINE** | Laptop/WiFi not reachable | Check the server and WiFi |
| **ULANGI** (GAGAL) | No answer within 40 s | Check the ESP32-CAM is powered and wired |
| **TUTUP!** | Door left open > 20 s | Push the door until it clicks |
| **TANPA IZIN** | Door opened without a valid scan | Shown on the dashboard as a warning |

If the door isn't opened within 8 s after **BUKA**, the box locks again.

---

## 5. Getting good photos

Every photo is saved on the dashboard; look at it when a scan fails.

- **Fixed position:** mark the spot (or make a small window) about 10–15 cm from the camera so the
  label is always at the same distance.
- **Focus:** open `http://<esp32cam-ip>/foto` in a browser to take a test photo. If the label is blurry,
  turn the camera lens slightly (it may be held by a small dot of glue) and check again.
- **Light:** even light, no reflections on glossy labels. Change `FLASH_LEVEL` (lower if the label
  shines, higher if the photo is dark).
- The server reads both the **QR code** and the **barcode** on the label, so either one being
  readable is enough.

---

## 6. Testing with Serial Monitor

Main ESP32, 115200 baud:

| Command | Action |
|---|---|
| `foto` | Same as pressing the button |
| `ping` | Test the wire to the ESP32-CAM: the dashboard shows "Uji kabel: kamera menerima PING" |
| `buka` | Unlock without scanning |
| `status` | Show door, lock, WiFi and server status |

---

## 7. Troubleshooting

| Problem | Check |
|---|---|
| Dashboard says **Offline** / **Sebagian** | It shows which board is offline. Same WiFi? `SERVER_URL` matches the laptop IP in **both** sketches? Server running? |
| OLED **SERVER OFFLINE** when pressing the button | The main ESP32 can't reach the laptop. Type `status` in its Serial Monitor |
| OLED **GAGAL** (no photo arrived) | Wire main GPIO25 → CAM GPIO14 and shared GND (test with `ping`); ESP32-CAM WiFi |
| ESP32-CAM keeps rebooting | Power supply too weak; use a 5V 2A adapter |
| Always **TIDAK TERBACA** | Look at the photo on the dashboard: blurry → fix focus; dark → raise `FLASH_LEVEL`; label cut off → fix position |
| **Buka pintu** on the website fails | The main ESP32 must be online (green on the dashboard) |
| Laptop IP changed | Update `SERVER_URL` in **both** sketches and upload again |

---

## 8. Project structure

```
kotak_paket/
├── firmware/
│   ├── kotak_paket_esp32/      main ESP32: button, lock, door sensor, OLED, LEDs
│   └── kotak_paket_esp32cam/   ESP32-CAM: takes photo, sends to laptop
└── server/
    ├── app.py                  web server + API
    ├── decoder.py              reads QR codes and barcodes from photos
    ├── db.py                   SQLite: resi, scans, events
    ├── test_server.py          tests without hardware
    ├── templates/, static/     website pages
    └── data/                   database and photos (created automatically)
```

### API (for the future mobile app)

| Method | Path | Purpose |
|---|---|---|
| GET | `/api/status` | Box online, door state, recent events |
| GET | `/api/scans?limit=20` | Recent scans |
| GET | `/api/resi` | List resi |
| POST | `/api/resi` | Add resi: `{"nomor": "...", "catatan": "..."}` |
| DELETE | `/api/resi/<id>` | Delete resi |
| POST | `/api/open` | Unlock the door remotely |
| GET | `/foto/<name>` | Scan photo |
| POST | `/api/scan` | (ESP32-CAM) send photo, body `image/jpeg` |
| POST | `/api/event` | (main ESP32) door event `{"jenis": "door_open"}` |
| POST | `/api/hello` | (ESP32-CAM) heartbeat `{"ip": "..."}` |
| GET | `/api/box?last=<id>` | (main ESP32, every second) newest scan result after `<id>` and pending "Buka pintu" |
