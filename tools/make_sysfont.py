#!/usr/bin/env python3
"""Draws the console's font, renderer/conchars.pcx: 16 by 16 cells of 8 by 8 pixels, the upper half in a second colour.

    python3 tools/make_sysfont.py

Each letter is seven or eight rows of five pixels, one hex number a row, drawn for this project.
"""
import struct
from pathlib import Path

GLYPHS = """
!04040404000004 "0A0A0A00000000 #0A0A1F0A1F0A0A $040F140E051E04 %18190204081303 &0C12140815120D '0C040800000000 (02040808080402
)08040202020408 *0004150E150400 +0004041F040400 ,000000000C0408 -0000001F000000 .00000000000C0C /00010204081000 00E11131519110E
1040C040404040E 20E11010204081F 31F02040201110E 402060A121F0202 51F101E0101110E 60608101E11110E 71F010204080808 80E11110E11110E
90E11110F01020C :000C0C000C0C00 ;000C0C000C0408 <02040810080402 =00001F001F0000 >08040201020408 ?0E110102040004 @0E11010D15150E
A0E11111F111111 B1E11111E11111E C0E11101010110E D1C12111111121C E1F10101E10101F F1F10101E101010 G0E11101711110F H1111111F111111
I0E04040404040E J0702020202120C K11121418141211 L1010101010101F M111B1515111111 N11111915131111 O0E11111111110E P1E11111E101010
Q0E11111115120D R1E11111E141211 S0F10100E01011E T1F040404040404 U1111111111110E V11111111110A04 W1111111515150A X11110A040A1111
Y1111110A040404 Z1F01020408101F [0E08080808080E \\00100804020100 ]0E02020202020E ^040A1100000000 _0000000000001F `08040200000000
a00000E010F110F b1010161911111E c00000E1010110E d01010D1311110F e00000E111F100E f0609081C080808 g00000F11110F010E h10101619111111
i04000C0404040E j020006020202120C k10101214181412 l0C04040404040E m00001A15151111 n00001619111111 o00000E1111110E p00001E11111E1010
q00000F11110F0101 r00001619101010 s00000E100E011E t08081C08080906 u0000111111130D v00001111110A04 w0000111115150A x0000110A040A11
y00001111110F010E z00001F0204081F {02040408040402 |04040404040404 }08040402040408 ~00000815020000
"""
COLOURS = {1: (216, 216, 216), 2: (110, 210, 90)}
CLEAR, SIDE = 255, 128


def picture():
    pixels = bytearray([CLEAR]) * (SIDE * SIDE)
    cells = {ord(entry[0]): bytes.fromhex(entry[1:]) for entry in GLYPHS.split()}
    cells[11] = bytes([0x1F] * 8)  # the cursor
    for code, rows in cells.items():
        for half in (0, 1):
            left, top = (code % 16) * 8 + 1, (code // 16 + 8 * half) * 8
            for y, row in enumerate(rows):
                for x in range(5):
                    if row >> (4 - x) & 1:
                        pixels[(top + y) * SIDE + left + x] = half + 1
    return pixels


def pcx(pixels):
    head = struct.pack("<4B6H", 10, 5, 1, 8, 0, 0, SIDE - 1, SIDE - 1, SIDE, SIDE) + bytes(49)
    head += struct.pack("<BHH", 1, SIDE, 1)
    body = bytearray()
    for y in range(SIDE):
        row, x = pixels[y * SIDE:(y + 1) * SIDE], 0
        while x < SIDE:
            run = 1
            while x + run < SIDE and run < 63 and row[x + run] == row[x]:
                run += 1
            if run > 1 or row[x] >= 0xC0:
                body.append(0xC0 | run)
            body.append(row[x])
            x += run
    palette = bytearray(768)
    for index, colour in COLOURS.items():
        palette[index * 3:index * 3 + 3] = bytes(colour)
    return head.ljust(128, b"\0") + bytes(body) + b"\x0c" + bytes(palette)


if __name__ == "__main__":
    (Path(__file__).resolve().parents[1] / "renderer/conchars.pcx").write_bytes(pcx(picture()))
