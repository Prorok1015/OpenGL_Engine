#!/usr/bin/env python3
"""The generated pictures of the UI kit and of the sandbox's UI scene (#1638). Run from the repository root; a picture
that is there already is written again with the same bytes. An engine .txm.desc keeps its __guid; a project's has none
and names its picture by {guid, path}, as a project needs no migration (#1638)."""
import json
import struct
import uuid
import zlib
from pathlib import Path

FRAME_SIDE = 32
FRAME_BORDER = 8
ART_SIDE = 64
ART_COUNT = 12


def png(width, height, pixel):
    rows = b''.join(b'\x00' + b''.join(bytes(pixel(x, y)) for x in range(width)) for y in range(height))

    def chunk(kind, data):
        return struct.pack('>I', len(data)) + kind + data + struct.pack('>I', zlib.crc32(kind + data))

    header = struct.pack('>IIBBBBB', width, height, 8, 6, 0, 0, 0)
    return b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', header) + chunk(b'IDAT', zlib.compress(rows, 9)) + chunk(b'IEND', b'')


def frame_pixel(x, y):
    """A rounded frame: a light rim two pixels wide, a darker middle that stretches, clear corners."""
    inner = FRAME_BORDER - 1
    dx = max(inner - x, x - (FRAME_SIDE - 1 - inner), 0)
    dy = max(inner - y, y - (FRAME_SIDE - 1 - inner), 0)
    edge = min(x, y, FRAME_SIDE - 1 - x, FRAME_SIDE - 1 - y)
    if dx * dx + dy * dy > inner * inner:
        return (0, 0, 0, 0)
    rim = edge < 2 or (dx and dy and dx * dx + dy * dy > (inner - 2) * (inner - 2))
    return (255, 255, 255, 255) if rim else (176, 176, 176, 255)


def art_pixel(index, premultiplied):
    """One of a few abstract pictures: stripes, checks or rings in two colours of its own."""
    first = (60 + index * 37 % 190, 60 + index * 83 % 190, 60 + index * 131 % 190)
    second = (255 - first[2], 255 - first[0], 255 - first[1])

    def pixel(x, y):
        kind = index % 3
        if kind == 0:
            which = (x + y) // 8 % 2
        elif kind == 1:
            which = (x // 16 + y // 16) % 2
        else:
            which = int(((x - 32) ** 2 + (y - 32) ** 2) ** 0.5) // 8 % 2
        colour = first if which else second
        # A soft left edge: what tells a premultiplied picture from a straight one.
        alpha = min(255, 32 + x * 16)
        if premultiplied:
            colour = tuple(channel * alpha // 255 for channel in colour)
        return (*colour, alpha)

    return pixel


def write_texture(folder, name, data_root, side, pixel):
    folder.mkdir(parents=True, exist_ok=True)
    (folder / f'{name}.png').write_bytes(png(side, side, pixel))
    desc = folder / f'{name}.txm.desc'
    path = f'{data_root}/{name}.png'
    if data_root.startswith('res://'):
        meta = json.loads((folder / f'{name}.png.resource').read_text(encoding='utf-8'))
        own_id = ''
        data = f'''{{
        "guid" : "{meta['__guid']}",
        "path" : "{path}"
    }}'''
    else:
        guid = json.loads(desc.read_text(encoding='utf-8'))['__guid'] if desc.exists() else str(uuid.uuid4())
        own_id = f'\n    "__guid" : "{guid}",'
        data = f'"{path}"'
    desc.write_text(f'''{{
    "__type" : "texture_2d_desc",
    "__version" : 1,{own_id}
    "name" : "{name}",
    "header" : {{
        "type" : "texture_2d",
        "usage" : "sampled",
        "wrap" : "clamp_to_edge",
        "mag" : "linear",
        "min" : "linear",
        "data" : {{
            "extent" : {{
                "width" : 0,
                "height" : 0,
                "depth" : 0
            }},
            "mip_levels" : 1,
            "format" : "RGBA8"
        }}
    }},
    "data" : {data}
}}
''', encoding='utf-8', newline='\n')


def main():
    write_texture(Path('core/res/ui/textures'), 'frame', 'engine://ui/textures', FRAME_SIDE, frame_pixel)
    for index in range(ART_COUNT):
        write_texture(Path('projects/sandbox/res/ui/textures'), f'art_{index:02}', 'res://ui/textures', ART_SIDE,
                      art_pixel(index, premultiplied=index % 2 == 1))


if __name__ == '__main__':
    main()
