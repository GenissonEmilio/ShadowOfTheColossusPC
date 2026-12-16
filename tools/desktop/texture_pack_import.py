"""Prepare renderer IDs for external packs using original texture pixels."""
from collections import Counter, defaultdict
import hashlib
import json
import os
from pathlib import Path
import re
import struct

from language import translate as tr

USA = "scus97472"
IMAGE_TYPES = {".png", ".dds"}
NATIVE_ID = re.compile(r"[0-9a-f]{16}")
PCSX2_NAME = re.compile(
    r"([0-9a-f]{1,16})(?:-([0-9a-f]{1,16}))?"
    r"(?:-r([0-9]{1,4}x[0-9]{1,4}|[0-9a-f]{1,16}))?"
    r"-([0-9a-f]{8})(?:-mip([0-9]{1,2}))?\.(?:png|dds)", re.IGNORECASE,
)
SERIAL = re.compile(r"(s[a-z]{3})[-_]?([0-9]{3})\.?([0-9]{2})", re.IGNORECASE)
MAP_HEADER = "SOTC_TEXTURE_MAP_V1\n"
CACHE_VERSION = 2
MAX_ENTRIES = 50_000
MAX_MAP_BYTES = 8 * 1024 * 1024
GS_ALPHA = bytes(min(255, value * 2) for value in range(256))


class MissingTextureDumps(ValueError):
    pass


def serial_id(name):
    match = SERIAL.fullmatch(name)
    return "".join(match.groups()).lower() if match else None


def pcsx2_id(name):
    match = PCSX2_NAME.fullmatch(name)
    if not match:
        return None
    bitmap, palette, region, bits, mip = match.groups()
    if region and "x" in region.lower():
        width, height = map(int, region.lower().split("x"))
        if max(width, height) > 4096 or (width == 0 and height == 0):
            return None
        region = (width, height)
    elif region:
        region = int(region, 16)
    # Bit 14 was TCC in older PCSX2 names and is now reserved.
    return int(bitmap, 16), int(palette, 16) if palette else None, region, int(bits, 16) & ~(1 << 14), int(mip or 0)


def image_paths(directory, *, skip_dumps=False):
    paths = []
    for parent, folders, filenames in os.walk(directory):
        folders[:] = [name for name in folders if not Path(parent, name).is_symlink()
                      and (not skip_dumps or name.casefold() != "dumps")]
        for name in filenames:
            path = Path(parent, name)
            if path.suffix.lower() in IMAGE_TYPES and not path.is_symlink() and path.is_file():
                paths.append(path)
                if len(paths) > MAX_ENTRIES:
                    raise ValueError(tr("O pacote excede o limite de arquivos de textura."))
    return sorted(paths)


def pcsx2_folders(folder):
    """Find a selected replacements folder, a serial directory, or a pack wrapper."""
    if folder.name.casefold() == "dumps":
        raise ValueError(tr("Nenhum PNG ou DDS com nome de textura do port ou do PCSX2 foi encontrado."))
    levels = [folder]
    candidates = []
    for _ in range(3):
        next_level = []
        for directory in levels:
            if directory.name.casefold() == "replacements":
                candidates.append(directory)
                continue
            children = [path for path in directory.iterdir() if path.is_dir() and not path.is_symlink()
                        and path.name.casefold() != "dumps"]
            replacements = [path for path in children if path.name.casefold() == "replacements"]
            candidates.extend(replacements)
            if not replacements:
                next_level.extend(children)
        if candidates:
            break
        levels = next_level
        if len(levels) > MAX_ENTRIES:
            raise ValueError(tr("O pacote excede o limite de arquivos de textura."))
    identified = [(path, next((serial for parent in (path, *path.parents)
                               if (serial := serial_id(parent.name))), None)) for path in (candidates or [folder])]
    compatible = [path for path, serial in identified if serial in (None, USA)]
    if not compatible:
        raise ValueError(tr("Este pacote identifica outra edição do jogo. O importador aceita a edição USA (SCUS-97472)."))
    if len(compatible) != 1:
        raise ValueError(tr("Há mais de uma pasta de substituições. Selecione a pasta replacements da edição USA."))
    return compatible[0]


def file_metadata(path):
    metadata = path.stat()
    return metadata.st_size, metadata.st_mtime_ns, metadata.st_ctime_ns, metadata.st_ino


def path_stamp(root, paths, sizes, metadata, fingerprint, *, hash_pixels=False):
    fingerprint.update(struct.pack("<Q", len(paths)))
    for path in paths:
        length, modified, _, _ = metadata[path]
        size = sizes.get(path)
        fingerprint.update(os.fsencode(path.relative_to(root)))
        fingerprint.update(b"\0" + struct.pack("<QQII", length, modified & ((1 << 64) - 1), *(size or (0, 0))))
        if size and hash_pixels:
            with path.open("rb") as stream:
                fingerprint.update(hashlib.file_digest(stream, "sha256").digest())


def exact_pixels(path, size, *, pcsx2):
    """Hash straight RGBA, accounting for the port's GS alpha expansion."""
    import gi
    gi.require_version("GdkPixbuf", "2.0")
    from gi.repository import GdkPixbuf, GLib

    try:
        image = GdkPixbuf.Pixbuf.new_from_file(str(path))
    except GLib.Error:
        return set()
    width, height = size
    if (width, height) != (image.get_width(), image.get_height()) or image.get_bits_per_sample() != 8:
        return set()
    if not image.get_has_alpha():
        image = image.add_alpha(False, 0, 0, 0)
    rgba = image.get_pixels()
    stride = image.get_rowstride()
    pitch = width * 4
    if stride != pitch:
        rgba = b"".join(rgba[offset:offset + pitch] for offset in range(0, stride * height, stride))
    if pcsx2:
        # PCSX2 can save the unscaled GS alpha while the port exports 0..255.
        expanded = bytearray(rgba)
        expanded[3::4] = rgba[3::4].translate(GS_ALPHA)
        rgba = expanded
    return {(*size, hashlib.sha256(rgba).digest())}


def match_replacements(replacements, originals, native, dimensions, relative_to):
    by_texture = defaultdict(dict)
    stats = Counter(matched=0, unmatched=0, ambiguous=0, ignored=0)
    for path in replacements:
        key = pcsx2_id(path.name)
        if key is None or key[-1] or not (size := dimensions(path)):
            stats["ignored"] += 1
            continue
        by_texture[key].setdefault(path.suffix.lower(), []).append((path, size))
    if not by_texture:
        return {}, stats

    # PCSX2 dumps only matter for texture IDs present in this pack.
    dump_pixels = defaultdict(set)
    for path in originals:
        key = pcsx2_id(path.name)
        if key in by_texture and path.suffix.lower() == ".png" and (size := dimensions(path)):
            pixels = exact_pixels(path, size, pcsx2=True)
            if pixels:
                dump_pixels[key].add(frozenset(pixels))
    wanted = {token for group in dump_pixels.values() for pixels in group for token in pixels}
    sizes = {(w, h) for w, h, _ in wanted}
    native_pixels = defaultdict(set)
    for path in native:
        if sizes and (size := dimensions(path)) in sizes:
            for token in exact_pixels(path, size, pcsx2=False) & wanted:
                native_pixels[token].add(path.stem)

    candidates = defaultdict(list)
    for key, variants in by_texture.items():
        dumps = dump_pixels[key]
        if len(dumps) > 1 or any(len(paths) > 1 for paths in variants.values()):
            stats["ambiguous"] += 1
            continue
        if not dumps:
            stats["unmatched"] += 1
            continue
        tokens, = dumps
        ids = {native_id for token in tokens for native_id in native_pixels[token]}
        if len(ids) != 1:
            stats["ambiguous" if ids else "unmatched"] += 1
            continue
        width, height, _ = next(iter(tokens))
        files = []
        for choices in variants.values():
            (path, (w, h)), = choices
            relative = path.relative_to(relative_to).as_posix()
            if w * height == h * width and safe_relative(relative):
                files.append(relative)
            else:
                stats["ignored"] += 1
        if files:
            candidates[next(iter(ids))].append(files)
    matches = {}
    for native_id, files in candidates.items():
        if len(files) == 1:
            matches[native_id] = files[0]
            stats["matched"] += 1
        else:
            stats["ambiguous"] += len(files)
    return matches, stats


def prepare_pcsx2(folder, exports, supplied_dumps, dimensions, cached):
    replacements = pcsx2_folders(folder)
    paths = image_paths(replacements, skip_dumps=True)
    if not any(pcsx2_id(path.name) is not None for path in paths):
        raise ValueError(tr("Nenhum PNG ou DDS com nome de textura do port ou do PCSX2 foi encontrado."))
    dumps = supplied_dumps if supplied_dumps is not None else replacements.parent / "dumps"
    originals = image_paths(dumps) if dumps.is_dir() else []
    originals = [path for path in originals if path.suffix.lower() == ".png"]
    if not originals:
        raise MissingTextureDumps(tr("Selecione a pasta dumps com os PNGs originais exportados pelo PCSX2 na edição USA."))
    native = sorted(path for path in exports.glob("*.png") if NATIVE_ID.fullmatch(path.stem) and int(path.stem, 16) and path.is_file())
    if not native:
        raise ValueError(tr("Ative a exportação de texturas do port e visite as mesmas cenas antes de importar."))

    metadata = {path: file_metadata(path) for group in (paths, originals, native) for path in group}
    sizes = {}
    pack_ids = set()
    for path in paths:
        key = pcsx2_id(path.name)
        if key is not None and not key[-1] and (size := dimensions(path)):
            sizes[path] = size
            pack_ids.add(key)
    dump_sizes = set()
    for path in originals:
        if pcsx2_id(path.name) in pack_ids and (size := dimensions(path)):
            sizes[path] = size
            dump_sizes.add(size)
    if dump_sizes:
        for path in native:
            if (size := dimensions(path)) in dump_sizes:
                sizes[path] = size

    # Replacement pixels are loaded at runtime. Only the validated dimensions
    # affect the map. Dump and export pixels can change a match at the same size.
    fingerprint = hashlib.sha256(f"pcsx2-v{CACHE_VERSION}\0{folder}\0{dumps}\0".encode("utf-8"))
    path_stamp(folder, paths, sizes, metadata, fingerprint)
    path_stamp(dumps, originals, sizes, metadata, fingerprint, hash_pixels=True)
    path_stamp(exports, native, sizes, metadata, fingerprint, hash_pixels=True)
    digest = fingerprint.hexdigest()
    if cached and cached.get("key") == digest:
        matches, stats = None, cached["report"]
    else:
        matches, stats = match_replacements(paths, originals, native, sizes.get, folder)
    for path, stamp in metadata.items():
        if file_metadata(path) != stamp:
            raise OSError(tr("Um arquivo de textura mudou durante a importação. Tente novamente."))
    return matches, dict(stats), digest, dumps


def prepare_manifest(folder, dimensions):
    manifest_path = folder / "texture-map.json"
    if manifest_path.stat().st_size > MAX_MAP_BYTES:
        raise ValueError(tr("O manifesto de texturas é grande demais."))
    def unique_fields(pairs):
        fields = dict(pairs)
        if len(fields) != len(pairs):
            raise ValueError(tr("O manifesto de texturas contém chaves duplicadas."))
        return fields

    manifest = json.loads(manifest_path.read_text(encoding="utf-8"), object_pairs_hook=unique_fields)
    if (not isinstance(manifest, dict) or manifest.get("version") not in (1, 2)
            or serial_id(str(manifest.get("serial", ""))) != USA
            or not isinstance(manifest.get("textures"), dict) or len(manifest["textures"]) > MAX_ENTRIES):
        raise ValueError(tr("Use um texture-map.json versão 1 ou 2 para a edição USA (SCUS-97472)."))
    alpha = manifest.get("alpha") if manifest["version"] == 2 else "standard"
    if alpha not in ("standard", "gs"):
        raise ValueError(tr("O manifesto de texturas declara um formato de transparência inválido."))
    matches = {}
    stats = Counter(matched=0, unmatched=0, ambiguous=0, ignored=0)
    for native_id, entries in manifest["textures"].items():
        variants = {}
        if isinstance(entries, str):
            entries = [entries]
        if (not NATIVE_ID.fullmatch(native_id) or int(native_id, 16) == 0
                or not isinstance(entries, list) or not 1 <= len(entries) <= 2):
            stats["ignored"] += 1
            continue
        for entry in entries:
            if not safe_relative(entry):
                stats["ignored"] += 1
                continue
            path = folder / entry
            suffix = path.suffix.lower()
            try:
                contained = path.resolve(strict=True).is_relative_to(folder)
            except (OSError, RuntimeError):
                contained = False
            if suffix not in IMAGE_TYPES or not contained or not dimensions(path):
                stats["ignored"] += 1
                continue
            if suffix in variants:
                variants = {}
                stats["ambiguous"] += 1
                break
            variants[suffix] = entry
        if variants:
            matches[native_id] = list(variants.values())
    stats["matched"] = len(matches)
    return matches, dict(stats), alpha


def safe_relative(value):
    return (isinstance(value, str) and not any(ord(ch) < 32 or ord(ch) == 127 or 0xd800 <= ord(ch) <= 0xdfff or ch in '\\:<>|?*"' for ch in value)
            and all(part not in ("", ".", "..") and not part.endswith((".", " ")) for part in value.split("/")))


def report_text(report):
    return tr("{matched} adaptadas · {unmatched} sem correspondência · {ambiguous} ambíguas · {ignored} ignoradas").format(**report)


def encode_map(matches):
    rows = [(native_id, path) for native_id, paths in sorted(matches.items())
            for path in sorted(paths) if safe_relative(path)]
    payload = MAP_HEADER + "".join(f"{native_id}\t{path}\n" for native_id, path in rows)
    if len(rows) > MAX_ENTRIES or len(payload.encode("utf-8")) > MAX_MAP_BYTES:
        raise ValueError(tr("O pacote excede o limite de arquivos de textura."))
    return payload
