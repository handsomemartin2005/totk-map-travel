"""Generate module assets from an existing local 1.2.1 RomFS."""
import array
from compression import zstd
import json
from pathlib import Path
import re
import struct
import sys

GEAR = re.compile(r"(?:Weapon_(?:Sword|Lsword|Spear|Bow|Shield)|Armor)_\w+$")

def sarc(data):
    start, = struct.unpack_from("<I", data, 12)
    count, = struct.unpack_from("<H", data, 26)
    names = 32 + count * 16 + 8
    for i in range(count):
        _, attr, first, last = struct.unpack_from("<4I", data, 32 + i * 16)
        off = names + 4 * (attr & 0xFFFFFF)
        yield data[off:data.index(b"\0", off)].decode(), data[start + first:start + last]


def names(data):
    sections = {}
    off = 32
    while off + 16 <= len(data):
        size, = struct.unpack_from("<I", data, off + 4)
        sections[data[off:off + 4]] = data[off + 16:off + 16 + size]
        off = (off + 16 + size + 15) & ~15
    labels, text = sections[b"LBL1"], sections[b"TXT2"]
    for bucket in range(struct.unpack_from("<I", labels)[0]):
        count, off = struct.unpack_from("<II", labels, 4 + bucket * 8)
        for _ in range(count):
            size = labels[off]
            label = labels[off + 1:off + 1 + size].decode()
            index, = struct.unpack_from("<I", labels, off + 1 + size)
            off += 5 + size
            if not label.endswith("_Name"):
                continue
            start, = struct.unpack_from("<I", text, 4 + index * 4)
            end = start
            while text[end:end + 2] not in (b"\0\0", b""):
                end += 2
            name = text[start:end].decode("utf-16-le", "replace").strip()
            if name and all(c >= " " for c in name):
                yield label[:-5], name



def generate(game, output, module):
    rom = game / "romfs"
    entries = {entry["path"]: entry for entry in json.loads((rom / "index.json").read_bytes())["files"]}
    with (rom / "romfs.bin").open("rb") as image:
        def read(path):
            entry = entries[path]
            image.seek(entry["offset"])
            return image.read(entry["size"])

        dictionaries = {}
        for _, raw in sarc(zstd.decompress(read("Pack/ZsDic.pack.zs"))):
            dictionary = zstd.ZstdDict(raw)
            dictionaries[dictionary.dict_id] = dictionary

        def decompress(path):
            raw = read(path)
            dictionary = dictionaries.get(zstd.get_frame_info(raw).dictionary_id)
            return zstd.decompress(raw, zstd_dict=dictionary)

        if module == "durability":
            messages = dict(sarc(decompress("Mals/CNzh.Product.121.sarc.zs")))
            labels = dict(names(messages["ActorMsg/Attachment.msbt"]))
            labels.update(names(messages["ActorMsg/PouchContent.msbt"]))
            with (output / "gear-names.tsv").open("w", encoding="utf-8") as stream:
                for actor, name in sorted(labels.items()):
                    if GEAR.fullmatch(actor) or actor.startswith(("Item_Enemy_", "SpObj_", "AsbObj_")):
                        print(actor, name, sep="\t", file=stream)
            return

        with (output / "heights.bin").open("wb") as stream:
            for layer in "GSU":
                for z in range(10):
                    for x in range(12):
                        tile = decompress(f"UI/Map/HeightMap/{layer}_{x:02}-{z:02}.bhtmp.zs")
                        if len(tile) != 80016 or struct.unpack_from("<II", tile) != (100, 100):
                            raise ValueError(f"Unexpected height tile {layer} {x} {z}")
                        values = array.array("f", (height if valid > 0 else float("nan")
                                                    for height, valid in struct.iter_unpack("<ff", tile[16:])))
                        values.tofile(stream)


if __name__ == "__main__":
    generate(Path(sys.argv[1]), Path(sys.argv[2]), sys.argv[3])
