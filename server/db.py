"""Penyimpanan SQLite: daftar resi, riwayat scan, dan kejadian pintu."""

import json
import re
import sqlite3
from datetime import datetime
from pathlib import Path

DB_PATH = Path(__file__).parent / "data" / "kotak_paket.db"

SCHEMA = """
CREATE TABLE IF NOT EXISTS resi (
    id      INTEGER PRIMARY KEY AUTOINCREMENT,
    nomor   TEXT NOT NULL UNIQUE,
    catatan TEXT NOT NULL DEFAULT '',
    status  TEXT NOT NULL DEFAULT 'aktif',      -- aktif | terpakai
    dibuat  TEXT NOT NULL,
    dipakai TEXT
);
CREATE TABLE IF NOT EXISTS scans (
    id        INTEGER PRIMARY KEY AUTOINCREMENT,
    waktu     TEXT NOT NULL,
    foto      TEXT NOT NULL,
    kode_json TEXT NOT NULL,
    hasil     TEXT NOT NULL,                    -- open | reject | none
    resi      TEXT,
    alasan    TEXT NOT NULL DEFAULT ''
);
CREATE TABLE IF NOT EXISTS events (
    id    INTEGER PRIMARY KEY AUTOINCREMENT,
    waktu TEXT NOT NULL,
    jenis TEXT NOT NULL
);
"""


def now() -> str:
    return datetime.now().isoformat(timespec="seconds")


def connect() -> sqlite3.Connection:
    DB_PATH.parent.mkdir(parents=True, exist_ok=True)
    conn = sqlite3.connect(DB_PATH)
    conn.row_factory = sqlite3.Row
    return conn


def init() -> None:
    with connect() as conn:
        conn.executescript(SCHEMA)


def normalize(raw: str) -> str:
    """Sama dengan normalize() di ESP32: huruf besar, hanya A-Z, 0-9 dan '-'."""
    return re.sub(r"[^A-Z0-9-]", "", raw.upper())


def _cocok(kode: str, nomor: str) -> bool:
    """Cocok jika sama persis, atau isi kode mengandung nomor resi (min. 8 karakter)."""
    return kode == nomor or (len(nomor) >= 8 and nomor in kode)


# ---------- resi ----------
def list_resi() -> list[dict]:
    with connect() as conn:
        rows = conn.execute("SELECT * FROM resi ORDER BY status, id DESC").fetchall()
    return [dict(r) for r in rows]


def add_resi(nomor: str, catatan: str = "") -> tuple[bool, str]:
    nomor = normalize(nomor)
    if len(nomor) < 6:
        return False, "Nomor resi minimal 6 karakter (huruf/angka)"
    try:
        with connect() as conn:
            conn.execute(
                "INSERT INTO resi (nomor, catatan, dibuat) VALUES (?, ?, ?)",
                (nomor, catatan.strip(), now()),
            )
    except sqlite3.IntegrityError:
        return False, "Resi sudah terdaftar"
    return True, nomor


def delete_resi(resi_id: int) -> bool:
    with connect() as conn:
        return conn.execute("DELETE FROM resi WHERE id = ?", (resi_id,)).rowcount > 0


def match_and_use(kode_list: list[str]) -> tuple[str, str | None, str]:
    """Cari resi aktif yang cocok. Hasil: (hasil, resi, alasan)."""
    kode_norm = [normalize(k) for k in kode_list]
    with connect() as conn:
        rows = conn.execute("SELECT * FROM resi").fetchall()
        for row in rows:
            if any(_cocok(k, row["nomor"]) for k in kode_norm):
                if row["status"] != "aktif":
                    return "reject", row["nomor"], "Resi sudah dipakai"
                conn.execute(
                    "UPDATE resi SET status = 'terpakai', dipakai = ? WHERE id = ?",
                    (now(), row["id"]),
                )
                return "open", row["nomor"], "Resi cocok"
    return "reject", None, "Resi belum terdaftar"


# ---------- scan & kejadian ----------
def add_scan(foto: str, kode: list[dict], hasil: str, resi: str | None, alasan: str) -> dict:
    with connect() as conn:
        cur = conn.execute(
            "INSERT INTO scans (waktu, foto, kode_json, hasil, resi, alasan) VALUES (?, ?, ?, ?, ?, ?)",
            (now(), foto, json.dumps(kode), hasil, resi, alasan),
        )
        row = conn.execute("SELECT * FROM scans WHERE id = ?", (cur.lastrowid,)).fetchone()
    return _scan_dict(row)


def list_scans(limit: int = 20) -> list[dict]:
    with connect() as conn:
        rows = conn.execute("SELECT * FROM scans ORDER BY id DESC LIMIT ?", (limit,)).fetchall()
    return [_scan_dict(r) for r in rows]


def latest_scan() -> dict | None:
    with connect() as conn:
        row = conn.execute("SELECT * FROM scans ORDER BY id DESC LIMIT 1").fetchone()
    return _scan_dict(row) if row else None


def _scan_dict(row: sqlite3.Row) -> dict:
    d = dict(row)
    d["kode"] = json.loads(d.pop("kode_json"))
    return d


def add_event(jenis: str) -> None:
    with connect() as conn:
        conn.execute("INSERT INTO events (waktu, jenis) VALUES (?, ?)", (now(), jenis))


def list_events(limit: int = 20) -> list[dict]:
    with connect() as conn:
        rows = conn.execute("SELECT * FROM events ORDER BY id DESC LIMIT ?", (limit,)).fetchall()
    return [dict(r) for r in rows]
