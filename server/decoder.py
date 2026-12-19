"""Membaca QR code dan barcode 1D dari foto JPEG kiriman ESP32-CAM.

Foto ESP32-CAM sering agak buram, pucat, dan kemerahan. Jadi gambar diolah dengan
beberapa cara, dicoba berurutan sampai ada kode yang terbaca. Urutan cara di _VARIAN
diambil dari uji pada foto asli kotak paket: dipertajam kuat setelah diperkecil
separuh adalah yang paling sering berhasil.
"""

import io

import zxingcpp
from PIL import Image, ImageChops, ImageFilter, ImageOps

LA = zxingcpp.Binarizer.LocalAverage

# (gambar dasar, skala, ketajaman unsharp (radius, persen) atau None, coba denoise)
#   "gray" = hitam-putih biasa
#   "min"  = kanal warna paling gelap: menghapus warna merah/pink, tinta hitam tetap gelap
#   "ac"   = "min" yang kontrasnya dinaikkan
#   "eq"   = hitam-putih yang histogramnya diratakan
_VARIAN = [
    ("gray", 0.5, (4, 300), True),
    ("min", 0.5, (4, 300), True),
    ("gray", 1.0, (4, 300), False),
    ("min", 0.35, (4, 300), False),
    ("ac", 0.5, (2, 200), False),
    ("eq", 0.35, (2, 200), True),
]


def _kode(img: Image.Image, denoise: bool = False) -> dict[str, dict]:
    found = {}
    for r in zxingcpp.read_barcodes(img, binarizer=LA, try_denoise=denoise):
        if getattr(r, "valid", True) and r.text and r.text not in found:
            found[r.text] = {"text": r.text, "format": r.format.name}
    return found


def _dasar(img: Image.Image) -> dict[str, Image.Image]:
    r, g, b = img.convert("RGB").split()
    gelap = ImageChops.darker(ImageChops.darker(r, g), b)
    gray = img.convert("L")
    return {
        "gray": gray,
        "min": gelap,
        "ac": ImageOps.autocontrast(gelap, cutoff=2),
        "eq": ImageOps.equalize(gray),
    }


def _variants(img: Image.Image):
    """Versi gambar yang dicoba berurutan: cepat dulu, lalu yang lebih berat."""
    yield img, False
    gray = ImageOps.autocontrast(img.convert("L"), cutoff=1)
    yield gray, False
    yield gray.resize((gray.width // 2, gray.height // 2), Image.Resampling.LANCZOS), False

    dasar = _dasar(img)
    for nama, skala, tajam, denoise in _VARIAN:
        im = dasar[nama]
        if skala != 1.0:
            im = im.resize((int(im.width * skala), int(im.height * skala)), Image.Resampling.LANCZOS)
        if tajam:
            im = im.filter(ImageFilter.UnsharpMask(radius=tajam[0], percent=tajam[1], threshold=0))
        yield im, denoise


def decode(data: bytes) -> list[dict]:
    """Kembalikan daftar kode unik: [{"text": ..., "format": ...}]."""
    img = Image.open(io.BytesIO(data))
    img = ImageOps.exif_transpose(img)
    img.load()

    for variant, denoise in _variants(img):
        found = _kode(variant, denoise)
        if found:
            return list(found.values())
    return []
