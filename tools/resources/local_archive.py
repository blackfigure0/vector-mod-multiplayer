from __future__ import annotations

import lzma
import struct
from pathlib import Path, PurePosixPath


MAGIC = b"DTRZ"
HEADER_SIZE = 9
INDEX_RECORD = struct.Struct("<IIII")


def read_cstring(data: bytes, offset: int) -> tuple[str, int]:
    end = data.find(b"\0", offset)
    if end < 0:
        raise ValueError(f"unterminated resource name at 0x{offset:x}")
    return data[offset:end].decode("utf-8"), end + 1


def safe_relative_name(name: str) -> Path:

    path = PurePosixPath(name.replace("\\", "/"))
    if path.is_absolute() or not path.parts or any(part in ("", ".", "..") for part in path.parts):
        raise ValueError(f"unsafe path in archive: {name!r}")
    if ":" in path.parts[0]:
        raise ValueError(f"unsafe drive path in archive: {name!r}")
    return Path(*path.parts)


def decode_lzma_member(member: bytes, expected_size: int, name: str) -> bytes:
    if len(member) < 13:
        raise ValueError(f"{name}: truncated LZMA member")
    properties = member[0]
    if properties >= 9 * 5 * 5:
        raise ValueError(f"{name}: invalid LZMA properties 0x{properties:02x}")
    lc = properties % 9
    remainder = properties // 9
    lp = remainder % 5
    pb = remainder // 5
    dictionary_size = struct.unpack_from("<I", member, 1)[0]
    member_size = struct.unpack_from("<Q", member, 5)[0]
    if member_size != expected_size:
        raise ValueError(
            f"{name}: member says {member_size} bytes, index says {expected_size}"
        )
    filters = [{
        "id": lzma.FILTER_LZMA1,
        "dict_size": max(dictionary_size, 4096),
        "lc": lc,
        "lp": lp,
        "pb": pb,
    }]
    result = lzma.decompress(member[13:], format=lzma.FORMAT_RAW, filters=filters)
    if len(result) != expected_size:
        raise ValueError(f"{name}: decoded {len(result)} bytes, expected {expected_size}")
    return result


def extract(archive: Path, output: Path) -> int:
    data = archive.read_bytes()
    if data[:4] != MAGIC:
        raise ValueError(f"{archive}: not a DTRZ archive")
    count = struct.unpack_from("<H", data, 4)[0]
    if len(data) < HEADER_SIZE:
        raise ValueError(f"{archive}: truncated archive header")

    offset = HEADER_SIZE
    names: list[str] = []
    for _ in range(count):
        name, offset = read_cstring(data, offset)
        names.append(name)

    for name in names:
        while True:
            if offset + 2 > len(data):
                raise ValueError(f"{archive}: truncated block list for {name}")
            block_id = struct.unpack_from("<H", data, offset)[0]
            offset += 2
            if block_id == 0xffff:
                break

    if offset + 4 > len(data):
        raise ValueError(f"{archive}: missing member index")
    version, index_count = struct.unpack_from("<HH", data, offset)
    offset += 4
    if version != 1 or index_count != count:
        raise ValueError(
            f"{archive}: unsupported index version/count {version}/{index_count}"
        )
    table_end = offset + count * INDEX_RECORD.size
    if table_end > len(data):
        raise ValueError(f"{archive}: truncated member index")
    records = [INDEX_RECORD.unpack_from(data, offset + i * INDEX_RECORD.size) for i in range(count)]

    output.mkdir(parents=True, exist_ok=True)
    written = 0
    for i, (name, record) in enumerate(zip(names, records)):
        member_offset, size_a, size_b, codec = record
        if codec != 0x200:
            raise ValueError(f"{name}: unsupported codec flag 0x{codec:x}")
        if size_a != size_b:
            raise ValueError(f"{name}: conflicting indexed sizes {size_a} and {size_b}")
        end = records[i + 1][0] if i + 1 < count else len(data)
        if member_offset < table_end or end <= member_offset or end > len(data):
            raise ValueError(f"{name}: invalid data range 0x{member_offset:x}..0x{end:x}")
        decoded = decode_lzma_member(data[member_offset:end], size_a, name)
        relative = safe_relative_name(name)
        destination = output / relative
        destination.parent.mkdir(parents=True, exist_ok=True)
        destination.write_bytes(decoded)
        written += len(decoded)
    return written