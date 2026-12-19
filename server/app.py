"""
Server laptop Kotak Paket Cerdas.

  ESP32-CAM  --POST /api/scan (foto JPEG)-->  server: baca QR/barcode, cocokkan resi
  server     --JSON {result: open|reject|none}-->  ESP32-CAM --> ESP32 utama (buka pintu)

Jalankan:  uv run app.py     lalu buka http://localhost:5000
"""

import socket
import time
from datetime import datetime
from pathlib import Path

from flask import Flask, jsonify, redirect, render_template, request, send_from_directory

import db
from decoder import decode

SCAN_DIR = Path(__file__).parent / "data" / "scans"
SCAN_DIR.mkdir(parents=True, exist_ok=True)
ONLINE_SECONDS = 70          # ESP32-CAM kirim "hello" tiap 30 dtk
UTAMA_ONLINE_SECONDS = 10    # ESP32 utama bertanya ke /api/box tiap 1 dtk
OPEN_BERLAKU = 15            # perintah "Buka pintu" dari website kedaluwarsa setelah 15 dtk

app = Flask(__name__)
db.init()

box = {"ip": None, "last_seen": 0.0, "pintu": "tidak diketahui",
       "utama_ip": None, "utama_seen": 0.0, "open_at": 0.0, "gagal_at": 0.0}
PINTU = {
    "door_open": "terbuka",
    "forced_open": "dibuka tanpa izin",
    "door_closed": "tertutup & terkunci",
    "timeout": "tertutup & terkunci",
}


def kode_hasil(resi: str | None, kode: list[dict]) -> str:
    """Teks singkat untuk OLED: resi yang cocok, atau kode pertama yang terbaca."""
    return resi or (kode[0]["text"] if kode else "")


def seen() -> None:
    box["last_seen"] = time.time()
    box["ip"] = request.remote_addr or box["ip"]


# ================== API UNTUK ESP32-CAM ==================
@app.post("/api/scan")
def api_scan():
    seen()
    data = request.get_data()
    if not data:
        return jsonify(result="error", alasan="foto kosong"), 400

    nama = datetime.now().strftime("%Y%m%d_%H%M%S_%f") + ".jpg"
    (SCAN_DIR / nama).write_bytes(data)

    try:
        kode = decode(data)
    except Exception as e:   # foto rusak / bukan JPEG
        app.logger.warning("Gagal membaca foto: %s", e)
        kode = []

    coba = request.args.get("coba", type=int, default=1)    # foto ke-berapa dalam satu scan
    dari = request.args.get("dari", type=int, default=1)
    if not kode and coba < dari:
        # Belum foto terakhir: minta ESP32-CAM memotret lagi. Tidak dicatat sebagai scan,
        # jadi ESP32 utama tetap menunggu dan dashboard tidak penuh "tidak terbaca".
        app.logger.info("Scan %s -> tidak terbaca, foto %d/%d, potret lagi", nama, coba, dari)
        return jsonify(result="ulang", resi="", code="", alasan="Tidak terbaca, potret lagi")

    if not kode:
        hasil, resi, alasan = "none", None, "Tidak ada QR/barcode terbaca"
    else:
        hasil, resi, alasan = db.match_and_use([k["text"] for k in kode])

    scan = db.add_scan(nama, kode, hasil, resi, alasan)
    app.logger.info("Scan %s -> %s %s (%s)", nama, hasil, resi or "", [k["text"] for k in kode])
    return jsonify(result=hasil, resi=resi or "", code=kode_hasil(resi, kode), alasan=alasan, scan=scan)


@app.post("/api/hello")
def api_hello():
    seen()
    ip = (request.get_json(silent=True) or {}).get("ip")
    if ip:
        box["ip"] = ip
    return jsonify(ok=True)


@app.post("/api/event")
def api_event():
    jenis = (request.get_json(silent=True) or {}).get("jenis", "")
    if jenis in ("ping", "cam_gagal"):       # dari ESP32-CAM; event pintu dari ESP32 utama
        seen()
    if jenis == "cam_gagal":                 # foto gagal dikirim: ESP32 utama berhenti menunggu
        box["gagal_at"] = time.time()
    if not jenis:
        return jsonify(ok=False), 400
    db.add_event(jenis)
    box["pintu"] = PINTU.get(jenis, box["pintu"])
    return jsonify(ok=True)


# ================== API UNTUK ESP32 UTAMA ==================
@app.get("/api/box")
def api_box():
    """Ditanya ESP32 utama tiap 1 dtk. ?last=<id scan terakhir yang sudah diproses>.

    Jawaban dibuat datar supaya mudah dibaca ESP32:
      {"last_id": 12, "id": 12, "hasil": "open|reject|none|", "code": "...", "open": 0|1, "gagal": 0|1}
    hasil kosong = tidak ada scan baru. open 1 = website meminta buka pintu.
    gagal 1 = ESP32-CAM tidak berhasil mengirim foto.
    """
    box["utama_seen"] = time.time()
    box["utama_ip"] = request.remote_addr
    last = request.args.get("last", type=int, default=-1)

    scan = db.latest_scan()
    last_id = scan["id"] if scan else 0
    hasil = code = ""
    if scan and last >= 0 and scan["id"] > last:
        hasil, code = scan["hasil"], kode_hasil(scan["resi"], scan["kode"])

    buka = 0
    if box["open_at"]:
        if time.time() - box["open_at"] < OPEN_BERLAKU:
            buka = 1
        box["open_at"] = 0.0                 # sekali ambil, lalu hapus
    gagal = 0
    if box["gagal_at"]:
        gagal = int(time.time() - box["gagal_at"] < OPEN_BERLAKU)
        box["gagal_at"] = 0.0
    return jsonify(last_id=last_id, id=last_id, hasil=hasil, code=code[:40], open=buka, gagal=gagal)


# ================== API UNTUK WEBSITE / APP ==================
@app.get("/api/status")
def api_status():
    online = time.time() - box["last_seen"] < ONLINE_SECONDS
    events = db.list_events(10)
    pintu = box["pintu"]
    if pintu == "tidak diketahui":            # server baru start: pakai kejadian pintu terakhir
        pintu = next((PINTU[e["jenis"]] for e in events if e["jenis"] in PINTU), pintu)
    return jsonify(
        online=online,
        ip=box["ip"],
        utama_online=time.time() - box["utama_seen"] < UTAMA_ONLINE_SECONDS,
        utama_ip=box["utama_ip"],
        last_seen=int(box["last_seen"]) or None,
        pintu=pintu,
        events=events,
    )


@app.get("/api/scans")
def api_scans():
    return jsonify(db.list_scans(int(request.args.get("limit", 20))))


@app.get("/api/resi")
def api_resi_list():
    return jsonify(db.list_resi())


@app.post("/api/resi")
def api_resi_add():
    body = request.get_json(silent=True) or request.form
    ok, info = db.add_resi(body.get("nomor", ""), body.get("catatan", ""))
    return (jsonify(ok=True, nomor=info), 201) if ok else (jsonify(ok=False, error=info), 400)


@app.delete("/api/resi/<int:resi_id>")
def api_resi_delete(resi_id: int):
    return jsonify(ok=db.delete_resi(resi_id))


@app.post("/api/open")
def api_open():
    if time.time() - box["utama_seen"] > UTAMA_ONLINE_SECONDS:
        return jsonify(ok=False, error="Kotak (ESP32 utama) sedang offline"), 503
    box["open_at"] = time.time()             # diambil ESP32 utama lewat /api/box
    db.add_event("manual_open")
    return jsonify(ok=True)


@app.get("/foto/<path:nama>")
def foto(nama: str):
    return send_from_directory(SCAN_DIR, nama)


# ================== HALAMAN WEB ==================
@app.get("/")
def page_index():
    return render_template("index.html")


@app.get("/resi")
def page_resi():                             # halaman lama: semuanya sekarang di halaman depan
    return redirect("/")


def lan_ip() -> str:
    """Alamat laptop di WiFi (yang dipakai ESP32-CAM). UDP connect tidak mengirim data apa pun."""
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
        s.connect(("10.255.255.255", 1))
        return s.getsockname()[0]


if __name__ == "__main__":
    try:
        ip = lan_ip()
    except OSError:
        raise SystemExit("Laptop belum tersambung ke WiFi. Sambungkan dulu, lalu jalankan lagi.")
    print(f"\n  Website      : http://{ip}:5000")
    print(f"  SERVER_URL   : \"http://{ip}:5000\"   <- harus sama dengan di sketch ESP32-CAM\n")
    app.run(host=ip, port=5000, debug=False)
