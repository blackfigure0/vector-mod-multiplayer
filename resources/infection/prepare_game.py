import argparse
import lzma
import shutil
import struct
import tempfile
from pathlib import Path


MAGIC = b'DTRZ'
HEADER_SIZE = 9
INDEX_RECORD = struct.Struct('<IIII')
ARCHIVE_MEMBER = 'infected.xml'


def encode_wardrobe(model: bytes) -> bytes:
    dictionary_size = 1 << 16
    filters = [{'id': lzma.FILTER_LZMA1, 'dict_size': dictionary_size, 'lc': 3, 'lp': 0, 'pb': 2}]
    compressed = lzma.compress(model, format=lzma.FORMAT_RAW, filters=filters)
    if lzma.decompress(compressed, format=lzma.FORMAT_RAW, filters=filters) != model:
        raise ValueError('Infection outfit failed its compression check')
    return b'\x5d' + struct.pack('<IQ', dictionary_size, len(model)) + compressed


def wardrobe_archive(model: bytes) -> bytes:
    header = struct.pack('<4sHHB', MAGIC, 1, 1, 0)
    filename = ARCHIVE_MEMBER.encode('ascii') + b'\0'
    directory = struct.pack('<HHHHH', 0, 0, 0xffff, 1, 1)
    payload_offset = len(header) + len(filename) + len(directory) + INDEX_RECORD.size
    index = INDEX_RECORD.pack(payload_offset, len(model), len(model), 0x200)
    return header + filename + directory + index + encode_wardrobe(model)


def append_wardrobe(source: Path, target: Path, model: bytes) -> None:
    data = source.read_bytes()
    if len(data) < HEADER_SIZE or data[:4] != MAGIC:
        raise ValueError('Expected a Vector level archive')
    count, = struct.unpack_from('<H', data, 4)
    if not 0 < count < 0xffff:
        raise ValueError('Unsupported number of Vector archive members')
    names_end = HEADER_SIZE
    for _ in range(count):
        end = data.find(b'\0', names_end, names_end + 256)
        if end <= names_end:
            raise ValueError('Invalid Vector archive member name')
        if data[names_end:end].lower() == ARCHIVE_MEMBER.encode('ascii'):
            raise ValueError('The source archive already contains the Infection outfit')
        names_end = end + 1
    directory = b''.join(struct.pack('<HHH', 0, index, 0xffff) for index in range(count))
    index_start = names_end + len(directory) + 4
    if data[names_end:index_start] != directory + struct.pack('<HH', 1, count):
        raise ValueError('Unsupported Vector level archive directory')
    payload = index_start + count * INDEX_RECORD.size
    if payload >= len(data):
        raise ValueError('Truncated Vector archive index')
    records = list(INDEX_RECORD.iter_unpack(data[index_start:payload]))
    offsets = [record[0] for record in records] + [len(data)]
    if offsets[0] < payload or any(left >= right for left, right in zip(offsets, offsets[1:])):
        raise ValueError('Invalid Vector archive member offsets')

    filename = ARCHIVE_MEMBER.encode('ascii') + b'\0'
    growth = len(filename) + 6 + INDEX_RECORD.size
    header = data[:4] + struct.pack('<H', count + 1) + data[6:names_end] + filename
    blocks = directory + struct.pack('<HHH', 0, count, 0xffff) + struct.pack('<HH', 1, count + 1)
    index = b''.join(INDEX_RECORD.pack(offset + growth, size, repeated, codec)
                     for offset, size, repeated, codec in records)
    index += INDEX_RECORD.pack(len(data) + growth, len(model), len(model), 0x200)
    with target.open('xb') as output:
        output.write(header + blocks + index + data[payload:] + encode_wardrobe(model))


def local_model(source):
    import sys
    sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
    from prepare_local_content import INPUTS, check, extract, outfit
    with tempfile.TemporaryDirectory() as work:
        root = Path(work)
        archive = root / "level_xml.dz"
        shutil.copyfile(source / archive.name, archive)
        check(archive, INPUTS[archive.name])
        extract(archive, root / "levels")
        return outfit(root / "levels")


def prepare_game(source: Path, destination: Path) -> None:
    source = source.resolve(strict=True)
    destination = destination.resolve()
    if not (source / 'Vector.exe').is_file() or not (source / 'level_xml.dz').is_file():
        raise ValueError('Choose the Windows Vector game directory')
    if destination.exists() or destination.is_relative_to(source):
        raise ValueError('Choose a new destination outside the source game directory')
    model = local_model(source)
    with tempfile.TemporaryDirectory(prefix='vector-infection-', dir=destination.parent) as staging:
        staging = Path(staging)
        archive = staging / 'level_xml.dz'
        append_wardrobe(source / archive.name, archive, model)
        copy = staging / 'game'
        shutil.copytree(source, copy)
        archive.replace(copy / archive.name)
        copy.rename(destination)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description='Prepare a private Vector installation with the Infection outfit')
    parser.add_argument('source', type=Path, nargs='?', help='Existing Vector game directory')
    parser.add_argument('destination', type=Path, nargs='?', help='New game directory in an existing parent directory')
    parser.add_argument('--pack-outfit', type=Path, metavar='ARCHIVE', help='Generate a standalone outfit archive')
    args = parser.parse_args()
    try:
        if args.pack_outfit:
            if not args.source or args.destination:
                parser.error('--pack-outfit requires the source game directory')
            model = local_model(args.source)
            with args.pack_outfit.open('xb') as archive:
                archive.write(wardrobe_archive(model))
        elif args.source and args.destination:
            prepare_game(args.source, args.destination)
        else:
            parser.error('provide both game directories or use --pack-outfit')
    except (OSError, ValueError, lzma.LZMAError) as error:
        parser.exit(1, f'{error}\n')