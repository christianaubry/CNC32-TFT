"""Capture d'écran du CNC32-TFT par le port série USB.

Le firmware répond à deux commandes (voir src/main.cpp) :
  SHOT       renvoie l'écran complet (zones LVGL compressées en plages)
  TAP x y    simule un appui au point (x, y)

Usage :
  python tools/screenshot.py COM6 shot:ecran.png
  python tools/screenshot.py COM6 tap:30,95 wait:1 shot:pilot.png tap:30,140 wait:1 shot:orig.png

Étapes possibles : tap:x,y   wait:secondes   shot:fichier.png
Nécessite pyserial (fourni avec PlatformIO : ~/.platformio/penv).
Le port est ouvert avec DTR/RTS à 0 pour ne pas redémarrer l'écran.
"""
import struct
import sys
import time
import zlib

import serial

W, H = 480, 320


def open_port(name):
    port = serial.Serial()
    port.port = name
    port.baudrate = 115200
    port.timeout = 0.2
    port.dtr = False
    port.rts = False
    port.open()
    if hasattr(port, "set_buffer_size"):
        port.set_buffer_size(rx_size=1 << 20)   # Windows : 4 Ko par défaut
    time.sleep(0.2)
    port.reset_input_buffer()
    return port


def screenshot(port):
    """Lit la capture par gros blocs (un octet à la fois serait trop lent :
    le tampon série de Windows déborderait), puis la décode en mémoire."""
    pixels = [0] * (W * H)
    port.reset_input_buffer()
    port.write(b"SHOT\n")
    buf = bytearray()
    i = 0
    deadline = time.time() + 120
    while time.time() < deadline:
        buf += port.read(max(1, port.in_waiting or 1))
        while True:
            nl = buf.find(b"\n", i)
            if nl < 0:
                break
            line = buf[i:nl].decode("latin-1").strip()
            if line == "SHOT END":
                return pixels
            if not line.startswith("SHOT "):
                i = nl + 1      # journal du firmware
                continue
            x1, y1, x2, y2 = map(int, line.split()[1:5])
            w = x2 - x1 + 1
            count = w * (y2 - y1 + 1)
            # la zone n'est décodée qu'une fois reçue en entier
            j, n = nl + 1, 0
            while n < count and j + 3 <= len(buf):
                n += buf[j]
                j += 3
            if n < count:
                break
            j, k = nl + 1, 0
            while k < count:
                run, color = buf[j], buf[j + 1] | (buf[j + 2] << 8)
                for q in range(k, k + run):
                    pixels[(y1 + q // w) * W + x1 + q % w] = color
                k += run
                j += 3
            i = j
    raise TimeoutError("pas de fin de capture")


def write_png(path, pixels):
    raw = bytearray()
    for y in range(H):
        raw.append(0)
        for c in pixels[y * W:(y + 1) * W]:
            r, g, b = (c >> 11) & 0x1F, (c >> 5) & 0x3F, c & 0x1F
            raw += bytes(((r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2)))

    def chunk(tag, data):
        body = tag + data
        return struct.pack(">I", len(data)) + body + struct.pack(">I", zlib.crc32(body))

    png = b"\x89PNG\r\n\x1a\n"
    png += chunk(b"IHDR", struct.pack(">IIBBBBB", W, H, 8, 2, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(bytes(raw), 9))
    png += chunk(b"IEND", b"")
    with open(path, "wb") as f:
        f.write(png)


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        sys.exit(1)
    port = open_port(sys.argv[1])
    for step in sys.argv[2:]:
        kind, _, arg = step.partition(":")
        if kind == "tap":
            x, y = arg.split(",")
            port.write(f"TAP {int(x)} {int(y)}\n".encode())
            time.sleep(0.4)
        elif kind == "wait":
            time.sleep(float(arg))
        elif kind == "shot":
            t = time.time()
            write_png(arg, screenshot(port))
            print(f"{arg} ({time.time() - t:.1f} s)")
        else:
            raise SystemExit(f"étape inconnue : {step}")
    port.close()


if __name__ == "__main__":
    main()
