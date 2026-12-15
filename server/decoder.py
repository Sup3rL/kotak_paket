"""Membaca QR code dan barcode 1D dari foto JPEG kiriman ESP32-CAM."""

import io

import zxingcpp
from PIL import Image, ImageFilter, ImageOps


def _variants(img: Image.Image):
    """Beberapa versi gambar, dicoba berurutan sampai ada kode yang terbaca."""
    yield img
    gray = ImageOps.autocontrast(img.convert("L"), cutoff=1)
    yield gray
    yield gray.resize((gray.width // 2, gray.height // 2), Image.Resampling.LANCZOS)
    yield gray.filter(ImageFilter.UnsharpMask(radius=2, percent=150, threshold=3))


def decode(data: bytes) -> list[dict]:
    """Kembalikan daftar kode unik: [{"text": ..., "format": ...}]."""
    img = Image.open(io.BytesIO(data))
    img = ImageOps.exif_transpose(img)
    img.load()

    for variant in _variants(img):
        found = {}
        for r in zxingcpp.read_barcodes(variant):
            if getattr(r, "valid", True) and r.text and r.text not in found:
                found[r.text] = {"text": r.text, "format": r.format.name}
        if found:
            return list(found.values())
    return []
