# Draws resources/app.ico: a table with a changed, an added and a removed cell. Needs Pillow.
import io
import struct
import sys
from pathlib import Path

from PIL import Image, ImageDraw

BACK, PLAIN = (0x17, 0x1C, 0x21, 255), (0x6E, 0x7A, 0x86, 255)
CHANGED, ADDED, REMOVED = (0xFF, 0xD0, 0x4A, 255), (0x4F, 0xD1, 0xAC, 255), (0xFF, 0x86, 0x66, 255)
CELLS = [[PLAIN, PLAIN, PLAIN], [PLAIN, CHANGED, PLAIN], [ADDED, PLAIN, REMOVED]]


def draw(size):
    # Every cell on whole pixels: the small ones stay sharp.
    gap = max(1, size // 16)
    cell = (size - 2 * max(1, round(size / 9)) - 2 * gap) // 3
    margin = (size - 3 * cell - 2 * gap) // 2
    end = size - 1 - (size - 3 * cell - 2 * gap) % 2
    scale = 4
    image = Image.new('RGBA', (size * scale, size * scale))
    ImageDraw.Draw(image).rounded_rectangle((0, 0, (end + 1) * scale - 1, (end + 1) * scale - 1), size * scale * 0.16, BACK)
    image = image.resize((size, size), Image.BOX)
    pen = ImageDraw.Draw(image)
    for y, row in enumerate(CELLS):
        for x, color in enumerate(row):
            left, top = margin + x * (cell + gap), margin + y * (cell + gap)
            pen.rounded_rectangle((left, top, left + cell - 1, top + cell - 1), size // 64, color)
    return image


def bitmap(image):
    size = image.width
    rows = image.transpose(Image.FLIP_TOP_BOTTOM).tobytes('raw', 'BGRA')
    mask = bytes((size + 31) // 32 * 4 * size)
    return struct.pack('<IiiHHIIiiII', 40, size, size * 2, 1, 32, 0, len(rows) + len(mask), 0, 0, 0, 0) + rows + mask


def png(image):
    out = io.BytesIO()
    image.save(out, 'PNG', optimize=True)
    return out.getvalue()


sizes = [16, 20, 24, 32, 40, 48, 64, 256]
parts = [bitmap(draw(s)) if s <= 32 else png(draw(s)) for s in sizes]
at = 6 + 16 * len(sizes)
head = struct.pack('<HHH', 0, 1, len(sizes))
for size, part in zip(sizes, parts):
    head += struct.pack('<BBBBHHII', size % 256, size % 256, 0, 0, 1, 32, len(part), at)
    at += len(part)
target = Path(__file__).resolve().parent.parent / 'resources' / 'app.ico'
target.write_bytes(head + b''.join(parts))
print(target, target.stat().st_size)
if len(sys.argv) > 1: # a picture to look at
    sheet = Image.new('RGB', (900, 560), (0xF1, 0xF3, 0xF5))
    sheet.paste((0x20, 0x20, 0x20), (0, 280, 900, 560))
    for y in (20, 300):
        x = 10
        for size in sizes[:-1]:
            image = draw(size)
            sheet.paste(image, (x, y), image)
            large = image.resize((96, 96), Image.NEAREST)
            sheet.paste(large, (x, y + 90), large)
            x += 110
    sheet.save(sys.argv[1])
