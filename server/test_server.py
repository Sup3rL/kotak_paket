"""
Uji server tanpa hardware: membuat foto palsu berisi QR/barcode, lalu mengirimnya
ke /api/scan seperti ESP32-CAM.  Jalankan:  uv run test_server.py
(memakai database sementara, data asli di data/ tidak tersentuh)
"""

import io
import tempfile
from pathlib import Path

import zxingcpp
from PIL import Image, ImageFilter

import db

db.DB_PATH = Path(tempfile.mkdtemp()) / "test.db"
import app as server  # noqa: E402  (impor setelah DB_PATH diganti)

server.SCAN_DIR = Path(tempfile.mkdtemp())
client = server.app.test_client()

RESI = "SPXID06166265208C"


def foto(kode: str | None, fmt=zxingcpp.BarcodeFormat.QRCode, size=120, blur=0.0, rotate=0) -> bytes:
    """Label kecil ditempel di 'foto' 1600x1200 abu-abu, seperti hasil ESP32-CAM."""
    canvas = Image.new("L", (1600, 1200), 170)
    if kode:
        w, h = (size, size) if fmt == zxingcpp.BarcodeFormat.QRCode else (size * 3, size)
        img = zxingcpp.write_barcode_to_image(zxingcpp.create_barcode(kode, fmt))
        code = Image.fromarray(img).convert("L").resize((w, h), Image.Resampling.NEAREST)
        label = Image.new("L", (code.width + 40, code.height + 40), 245)
        label.paste(code, (20, 20))
        label = label.rotate(rotate, expand=True, fillcolor=170)
        canvas.paste(label, (700, 500))
    if blur:
        canvas = canvas.filter(ImageFilter.GaussianBlur(blur))
    buf = io.BytesIO()
    canvas.save(buf, "JPEG", quality=80)
    return buf.getvalue()


def scan(data: bytes) -> dict:
    return client.post("/api/scan", data=data, content_type="image/jpeg").get_json()


def cek(nama: str, hasil: dict, harap: str) -> bool:
    ok = hasil["result"] == harap
    print(f"{'LULUS' if ok else 'GAGAL'}  {nama:<45} -> {hasil['result']:<7} {hasil['code']!r}")
    return ok


semua = []
r = client.post("/api/resi", json={"nomor": RESI, "catatan": "uji"})
semua.append(r.status_code == 201)
semua.append(client.post("/api/resi", json={"nomor": RESI}).status_code == 400)   # duplikat ditolak

semua.append(cek("tanpa kode", scan(foto(None)), "none"))
semua.append(cek("QR resi tak terdaftar", scan(foto("SPXID09999999999X")), "reject"))
semua.append(cek("QR resi terdaftar, kecil + blur + miring", scan(foto(RESI, size=110, blur=1.0, rotate=12)), "open"))
semua.append(cek("QR yang sama lagi (sekali pakai)", scan(foto(RESI)), "reject"))

client.post("/api/resi", json={"nomor": "JX1234567890"})
semua.append(cek("barcode Code128 terdaftar", scan(foto("JX1234567890", zxingcpp.BarcodeFormat.Code128, size=90)), "open"))

client.post("/api/resi", json={"nomor": "SPXID0611916481"})
semua.append(cek("QR berisi resi + teks lain", scan(foto("https://spx.co.id/track?id=SPXID0611916481")), "open"))

status = client.get("/api/resi").get_json()
semua.append(sum(1 for x in status if x["status"] == "terpakai") == 3)
semua.append(client.post("/api/event", json={"jenis": "door_open"}).get_json()["ok"])
semua.append(client.get("/api/status").get_json()["pintu"] == "terbuka")
semua.append(client.get("/").status_code == 200 and client.get("/resi").status_code == 302)

# ---- /api/box: cara ESP32 utama mengambil hasil & perintah buka ----
def box(last):
    return client.get(f"/api/box?last={last}").get_json()

awal = box(-1)                                      # pertama kali: tidak ada hasil, hanya id
semua.append(awal["hasil"] == "" and awal["last_id"] > 0)
scan(foto(None))                                    # tombol ditekan, foto tanpa kode
b = box(awal["last_id"])
semua.append(b["hasil"] == "none" and b["last_id"] == awal["last_id"] + 1)
semua.append(box(b["last_id"])["hasil"] == "")       # tidak dikirim dua kali
semua.append(client.post("/api/open").get_json()["ok"])   # website: Buka pintu
semua.append(box(b["last_id"])["open"] == 1)
semua.append(box(b["last_id"])["open"] == 0)         # perintah buka hanya sekali
print(f"{'LULUS' if all(semua[-6:]) else 'GAGAL'}  /api/box hasil + buka pintu dari website")

semua.append(box(b["last_id"])["gagal"] == 0)
semua.append(client.post("/api/event", json={"jenis": "cam_gagal"}).get_json()["ok"])
semua.append(box(b["last_id"])["gagal"] == 1)       # kamera gagal kirim foto
semua.append(box(b["last_id"])["gagal"] == 0)       # hanya sekali
print(f"{'LULUS' if all(semua[-4:]) else 'GAGAL'}  /api/box kamera gagal mengirim foto")

# ---- foto ulang: tidak terbaca di foto 1-2 dari 3 -> "ulang", tanpa dicatat sebagai scan ----
def scan_ke(data: bytes, coba: int, dari: int = 3) -> dict:
    return client.post(f"/api/scan?coba={coba}&dari={dari}", data=data, content_type="image/jpeg").get_json()

sebelum = box(-1)["last_id"]
semua.append(scan_ke(foto(None), 1)["result"] == "ulang")
semua.append(box(sebelum)["hasil"] == "")             # ESP32 utama tetap menunggu
semua.append(scan_ke(foto(None), 3)["result"] == "none")   # foto terakhir: hasil akhir
db.add_resi("SPXID07777777777X")
semua.append(scan_ke(foto("SPXID07777777777X"), 2)["result"] == "open")   # terbaca di foto ke-2
print(f"{'LULUS' if all(semua[-4:]) else 'GAGAL'}  foto ulang saat kode tidak terbaca")

print("\nSEMUA LULUS" if all(semua) else f"\nADA YANG GAGAL: {semua}")
raise SystemExit(0 if all(semua) else 1)
