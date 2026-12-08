#!/usr/bin/env python3
"""生成用于回归测试的合成 DICOM（无第三方依赖，不含任何真实患者数据）。

生成内容：
  - 显式 VR 小端（1.2.840.10008.1.2.1）
  - 16 位 MONOCHROME2
  - Rescale Slope=1, Intercept=-1024, RescaleType=HU
  - WindowCenter=40, WindowWidth=400
  - 像素值 1000..1063 的水平渐变（HU = -24..39）

用法：
  python scripts/make_test_dicom.py out.dcm 20000 2000
  python scripts/make_test_dicom.py out.dcm 32 32 2   # 多帧
  python scripts/make_test_dicom.py out.dcm 32 32 1 --bits-stored 12 --high-bit 15
  python scripts/make_test_dicom.py out.dcm 32 32 1 --big-endian

注意：宽高会直接决定文件大小（16 位未压缩，w*h*2 字节）；20000x2000 约 80 MB。
"""

import struct
import sys


def elem(group: int, element: int, vr: bytes, value: bytes, endian: str = "<") -> bytes:
    tag = struct.pack(endian + "HH", group, element)
    if vr in (b"OB", b"OW", b"OF", b"SQ", b"UT", b"UN"):
        return tag + vr + b"\x00\x00" + struct.pack(endian + "I", len(value)) + value
    return tag + vr + struct.pack(endian + "H", len(value)) + value


def ui(text: str) -> bytes:
    raw = text.encode().rstrip(b"\x00")
    return raw + (b"\x00" if len(raw) % 2 else b"")


def cs(text: str) -> bytes:
    raw = text.encode()
    return raw + (b" " if len(raw) % 2 else b"")


def ds(text: str) -> bytes:
    return cs(text)


def write_dicom(path: str, width: int, height: int, frames: int = 1,
                bits_stored: int = 16, high_bit: int | None = None,
                big_endian: bool = False, voi_function: str | None = None,
                voi_lut: bool = False, per_frame_groups: bool = False) -> None:
    frames = max(1, frames)
    if high_bit is None:
        high_bit = bits_stored - 1
    endian = ">" if big_endian else "<"
    left_shift = max(0, high_bit + 1 - bits_stored)
    sop = "1.2.840.10008.5.1.4.1.1.7"  # Secondary Capture
    instance = "1.2.826.0.1.3680043.10.1000.1"
    implementation = "1.2.826.0.1.3680043.10.1000"
    # 文件元信息组固定小端；数据集按参数选择显式 VR 小端 / 大端。
    transfer_syntax = ("1.2.840.10008.1.2.2" if big_endian
                       else "1.2.840.10008.1.2.1")

    meta = b""
    meta += elem(0x0002, 0x0001, b"OB", b"\x00\x01")
    meta += elem(0x0002, 0x0002, b"UI", ui(sop))
    meta += elem(0x0002, 0x0003, b"UI", ui(instance))
    meta += elem(0x0002, 0x0010, b"UI", ui(transfer_syntax))
    meta += elem(0x0002, 0x0012, b"UI", ui(implementation))
    meta = elem(0x0002, 0x0000, b"UL", struct.pack("<I", len(meta))) + meta

    def de(group: int, element: int, vr: bytes, value: bytes) -> bytes:
        return elem(group, element, vr, value, endian)

    dataset = b""
    dataset += de(0x0008, 0x0016, b"UI", ui(sop))
    dataset += de(0x0008, 0x0018, b"UI", ui(instance))
    dataset += de(0x0008, 0x0060, b"CS", cs("OT"))
    dataset += de(0x0028, 0x0002, b"US", struct.pack(endian + "H", 1))
    dataset += de(0x0028, 0x0004, b"CS", cs("MONOCHROME2"))
    if frames > 1:
        dataset += de(0x0028, 0x0008, b"IS", ds(str(frames)))
    dataset += de(0x0028, 0x0010, b"US", struct.pack(endian + "H", height))
    dataset += de(0x0028, 0x0011, b"US", struct.pack(endian + "H", width))
    dataset += de(0x0028, 0x0100, b"US", struct.pack(endian + "H", 16))
    dataset += de(0x0028, 0x0101, b"US", struct.pack(endian + "H", bits_stored))
    dataset += de(0x0028, 0x0102, b"US", struct.pack(endian + "H", high_bit))
    dataset += de(0x0028, 0x0103, b"US", struct.pack(endian + "H", 0))
    dataset += de(0x0028, 0x1050, b"DS", ds("40"))
    dataset += de(0x0028, 0x1051, b"DS", ds("400"))
    dataset += de(0x0028, 0x1052, b"DS", ds("-1024"))
    dataset += de(0x0028, 0x1053, b"DS", ds("1"))
    dataset += de(0x0028, 0x1054, b"CS", cs("HU"))
    if voi_function:
        dataset += de(0x0028, 0x1056, b"CS", cs(voi_function))
    if voi_lut:
        dataset += de(0x0028, 0x3010, b"SQ", b"")
    if per_frame_groups:
        dataset += de(0x5200, 0x9230, b"SQ", b"")

    # 每帧相同的水平渐变；当 HighBit 高于 BitsStored-1 时左对齐存储。
    pixels = bytearray()
    for frame in range(frames):
        values = [(1000 + frame * 1000 + (x * 64) // width) << left_shift
                  for x in range(width)]
        row = struct.pack(endian + "%dH" % width, *values)
        for _ in range(height):
            pixels.extend(row)
    dataset += de(0x7FE0, 0x0010, b"OW", bytes(pixels))

    with open(path, "wb") as stream:
        stream.write(b"\x00" * 128 + b"DICM" + meta + dataset)


def main() -> int:
    args = sys.argv[1:]
    if len(args) < 3:
        print("用法: python scripts/make_test_dicom.py <输出.dcm> <宽> <高> [帧数] "
              "[--bits-stored N] [--high-bit N] [--big-endian] [--voi-function NAME]",
              file=sys.stderr)
        return 2
    path = args[0]
    width = int(args[1])
    height = int(args[2])
    frames = 1
    bits_stored = 16
    high_bit = None
    big_endian = False
    voi_function = None
    voi_lut = False
    per_frame_groups = False
    index = 3
    if index < len(args) and not args[index].startswith("--"):
        frames = int(args[index])
        index += 1
    while index < len(args):
        if args[index] == "--bits-stored" and index + 1 < len(args):
            bits_stored = int(args[index + 1])
            index += 2
        elif args[index] == "--high-bit" and index + 1 < len(args):
            high_bit = int(args[index + 1])
            index += 2
        elif args[index] == "--big-endian":
            big_endian = True
            index += 1
        elif args[index] == "--voi-function" and index + 1 < len(args):
            voi_function = args[index + 1]
            index += 2
        elif args[index] == "--voi-lut":
            voi_lut = True
            index += 1
        elif args[index] == "--per-frame-groups":
            per_frame_groups = True
            index += 1
        else:
            print(f"未知参数：{args[index]}", file=sys.stderr)
            return 2
    if width <= 0 or height <= 0 or frames <= 0:
        print("宽高与帧数必须为正数", file=sys.stderr)
        return 2
    if not 1 <= bits_stored <= 16:
        print("BitsStored 必须在 1..16", file=sys.stderr)
        return 2
    if high_bit is None:
        high_bit = bits_stored - 1
    if high_bit < bits_stored - 1 or high_bit > 15:
        print("HighBit 必须 >= BitsStored-1 且 <= 15", file=sys.stderr)
        return 2
    write_dicom(path, width, height, frames, bits_stored, high_bit, big_endian,
                voi_function, voi_lut, per_frame_groups)
    mode = "big-endian" if big_endian else "little-endian"
    extra = f", VOI={voi_function}" if voi_function else ""
    if voi_lut:
        extra += ", VOILUT"
    if per_frame_groups:
        extra += ", PerFrameGroups"
    print(f"{path}: {width}x{height}x{frames}, {bits_stored}bit(HighBit={high_bit}), "
          f"{mode}{extra} ({width * height * frames * 2} 字节像素)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
