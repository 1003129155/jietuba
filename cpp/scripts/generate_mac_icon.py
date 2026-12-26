#!/usr/bin/env python3
"""Writes resources/macos/AppIcon.icns from resources/macos/appicon.svg. Needs PySide6.

Every size is rendered from the vector source, so no size is a scaled bitmap.
"""
import struct
from pathlib import Path

from PySide6.QtCore import QBuffer, QByteArray, QIODevice, QRectF, Qt
from PySide6.QtGui import QColor, QImage, QPainter
from PySide6.QtSvg import QSvgRenderer

RESOURCES = Path(__file__).resolve().parent.parent / "resources" / "macos"
# OSType of each PNG entry and its pixel size: 16 to 512 points at 1x and 2x.
ENTRIES = (("icp4", 16), ("ic11", 32), ("icp5", 32), ("ic12", 64), ("ic07", 128),
           ("ic13", 256), ("ic08", 256), ("ic14", 512), ("ic09", 512), ("ic10", 1024))


def draw_shadow(painter):
    """The soft drop shadow under the tile, in 1024 px canvas units."""
    painter.setPen(Qt.NoPen)
    spread = 26
    for step in range(spread):
        grow = spread / 2 - step
        painter.setBrush(QColor(0, 0, 0, 3))
        painter.drawRoundedRect(QRectF(100 - grow, 112 - grow, 824 + 2 * grow, 824 + 2 * grow), 186 + grow, 186 + grow)


def render(svg, size):
    image = QImage(size, size, QImage.Format_ARGB32_Premultiplied)
    image.fill(Qt.transparent)
    painter = QPainter(image)
    painter.setRenderHint(QPainter.Antialiasing)
    painter.scale(size / 1024, size / 1024)
    draw_shadow(painter)
    svg.render(painter, QRectF(0, 0, 1024, 1024))
    painter.end()
    return image


def png(image):
    data = QByteArray()
    buffer = QBuffer(data)
    buffer.open(QIODevice.WriteOnly)
    image.save(buffer, "PNG")
    return bytes(data)


def main():
    svg = QSvgRenderer(str(RESOURCES / "appicon.svg"))
    if not svg.isValid():
        raise SystemExit("appicon.svg does not load")
    body = b""
    for name, size in ENTRIES:
        data = png(render(svg, size))
        body += name.encode() + struct.pack(">I", len(data) + 8) + data
    (RESOURCES / "AppIcon.icns").write_bytes(b"icns" + struct.pack(">I", len(body) + 8) + body)


if __name__ == "__main__":
    main()
