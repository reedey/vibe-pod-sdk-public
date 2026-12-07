"""Use a project's square Plaza poster for its Vibe Mode thumbnail."""

import argparse
import shutil
import struct
import sys
import tempfile
from array import array
from copy import copy
from pathlib import Path
from zipfile import ZipFile

from PIL import Image


SIDE = 102
EXTRA_ID = 0x5650
MAX_PACKAGE_BYTES = 16 * 1024 * 1024


def make_thumbnail(poster: Path, title: str) -> bytes:
    if poster.stat().st_size > 2 * 1024 * 1024:
        raise ValueError("作品封面不得超过 2 MiB。")
    with Image.open(poster) as image:
        if image.format != "PNG" or image.width != image.height or not 1 <= image.width <= 2048:
            raise ValueError("作品封面需为最大 2048×2048 的方形 PNG。")
        layer = image.convert("RGBA").resize((SIDE, SIDE), Image.Resampling.LANCZOS)
    backdrop = Image.new("RGBA", layer.size, (8, 20, 24, 255))
    image = Image.alpha_composite(backdrop, layer).convert("RGB")
    pixels = array("H", ((r >> 3) << 11 | (g >> 2) << 5 | b >> 3 for r, g, b in image.getdata()))
    if sys.byteorder != "little":
        pixels.byteswap()
    label = title.encode("ascii") if title.isascii() and title.isprintable() else b""
    if len(label) > 64:
        raise ValueError("作品名称不得超过 64 个字节。")
    return b"VPC1" + bytes((SIDE, SIDE, len(label), 0)) + label + pixels.tobytes()


def replace_cover_field(old: bytes, thumbnail: bytes) -> bytes:
    fields = bytearray()
    offset = 0
    while offset < len(old):
        if len(old) - offset < 4:
            raise ValueError("安装包的 ZIP 扩展字段不完整。")
        field_id, size = struct.unpack_from("<HH", old, offset)
        end = offset + 4 + size
        if end > len(old):
            raise ValueError("安装包的 ZIP 扩展字段长度无效。")
        if field_id != EXTRA_ID:
            fields.extend(old[offset:end])
        offset = end
    fields.extend(struct.pack("<HH", EXTRA_ID, len(thumbnail)) + thumbnail)
    if len(fields) > 65535:
        raise ValueError("安装包的 ZIP 扩展字段超过容量。")
    return bytes(fields)


def embed_thumbnail(bundle: Path, thumbnail: bytes) -> None:
    with tempfile.NamedTemporaryFile(dir=bundle.parent, delete=False) as staging:
        output = Path(staging.name)
    try:
        with ZipFile(bundle) as original, ZipFile(output, "w", allowZip64=False) as updated:
            manifest = original.getinfo("manifest.json")
            for item in [manifest, *(entry for entry in original.infolist() if entry is not manifest)]:
                entry = copy(item)
                if item is manifest:
                    entry.extra = replace_cover_field(item.extra, thumbnail)
                with original.open(item) as source, updated.open(entry, "w") as target:
                    shutil.copyfileobj(source, target)
        if output.stat().st_size > MAX_PACKAGE_BYTES:
            raise ValueError("加入封面后设备安装包超过 16 MiB。")
        output.replace(bundle)
    finally:
        output.unlink(missing_ok=True)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("poster", type=Path)
    parser.add_argument("--title", default="")
    target = parser.add_mutually_exclusive_group(required=True)
    target.add_argument("--bundle", type=Path, help="为现有安装包写入缩略图")
    target.add_argument("--output", type=Path, help="输出旧版安装包旁的 .vpc 缩略图")
    args = parser.parse_args()
    try:
        thumbnail = make_thumbnail(args.poster, args.title)
        if args.bundle:
            embed_thumbnail(args.bundle, thumbnail)
        else:
            args.output.write_bytes(thumbnail)
    except (OSError, ValueError) as error:
        parser.exit(1, f"{error}\n")


if __name__ == "__main__":
    main()
