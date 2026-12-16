"""Persist the selected texture pack and optional PNG export."""
from os import linesep
from pathlib import Path
import hashlib
import json
import re
import struct
import tempfile

from language import translate as tr
from texture_pack_import import MAP_HEADER, MAX_MAP_BYTES, encode_map, prepare_manifest, prepare_pcsx2, report_text

TEXTURE_NAME = re.compile(r"[0-9a-f]{16}\.(?:png|dds)")
PNG_HEADER = b"\x89PNG\r\n\x1a\n\x00\x00\x00\x0dIHDR"
MAX_DIMENSION = 4096
MAX_IMAGE_BYTES = 64 * 1024 * 1024


def dds_dimensions(header, size):
    """Check the same 2D BC formats and mip lengths as the native loader."""
    if len(header) < 128 or not header.startswith(b"DDS "):
        return None
    length, _, height, width, _, depth, levels = struct.unpack_from("<7I", header, 4)
    pixel_format, pixel_flags, four_cc = struct.unpack_from("<II4s", header, 76)
    caps2, = struct.unpack_from("<I", header, 112)
    levels = max(1, levels)
    if (length != 124 or pixel_format != 32 or not pixel_flags & 4 or caps2 or depth > 1
            or not (0 < width <= MAX_DIMENSION and 0 < height <= MAX_DIMENSION)
            or levels > max(width, height).bit_length()):
        return None
    dimensions = width, height
    payload = size - 128
    if four_cc == b"DX10" and len(header) >= 148:
        dxgi, dimension, misc, array_size, alpha = struct.unpack_from("<5I", header, 128)
        if dimension != 3 or misc & 4 or array_size != 1 or alpha not in (0, 1, 3):
            return None
        block_bytes = {71: 8, 72: 8, 74: 16, 75: 16, 77: 16, 78: 16, 98: 16, 99: 16}.get(dxgi)
        payload -= 20
    else:
        block_bytes = {b"DXT1": 8, b"DXT3": 16, b"DXT5": 16}.get(four_cc)
    if block_bytes is None:
        return None
    for _ in range(levels):
        payload -= ((width + 3) // 4) * ((height + 3) // 4) * block_bytes
        width, height = max(1, width // 2), max(1, height // 2)
    return dimensions if payload >= 0 else None


class TextureMods:
    def __init__(self, library):
        self.config = library.directory / "texture-mods.json"
        self.exports = library.directory / "textures" / "exported"
        self.maps = self.exports.parent / "maps"

    def state(self):
        try:
            state = json.loads(self.config.read_text(encoding="utf-8"))
        except (OSError, ValueError):
            state = {}
        return state if isinstance(state, dict) else {}

    @staticmethod
    def absolute_path(value):
        return Path(value) if isinstance(value, str) and value and "\0" not in value and Path(value).is_absolute() else None

    def preferences(self):
        state = self.state()
        return self.absolute_path(state.get("pack")), state.get("export") is True

    @staticmethod
    def dimensions(path):
        try:
            size = path.stat().st_size
            if not 33 <= size <= MAX_IMAGE_BYTES or not path.is_file():
                return None
            dds = path.suffix.lower() == ".dds"
            with path.open("rb") as stream:
                header = stream.read(148 if dds else 24)
        except OSError:
            return None
        if dds:
            return dds_dimensions(header, size)
        if len(header) != 24 or not header.startswith(PNG_HEADER):
            return None
        width, height = struct.unpack(">II", header[16:])
        return (width, height) if 0 < width <= MAX_DIMENSION and 0 < height <= MAX_DIMENSION else None

    def map_path(self, cache):
        digest = cache.get("map") if isinstance(cache, dict) else None
        return self.maps / f"{digest}.tsv" if isinstance(digest, str) and re.fullmatch(r"[0-9a-f]{64}", digest) else None

    def set_pack(self, folder, *, pcsx2_dumps=None):
        state = self.state()
        if folder is None:
            state.update(pack=None, mapped=False)
            return self.save(state)

        folder = Path(folder).resolve(strict=True)
        if not folder.is_dir():
            raise ValueError(tr("Selecione a pasta que contém os arquivos de textura."))
        mapped = False
        if (folder / "texture-map.json").is_file():
            matches, report, alpha = prepare_manifest(folder, self.dimensions)
            cache = self.write_map(folder, matches, report, "manifest", alpha=alpha)
            mapped = True
        else:
            named = False
            for path in folder.iterdir():
                if TEXTURE_NAME.fullmatch(path.name) and path.is_file():
                    named = True
                    if self.dimensions(path):
                        break
            else:
                if named:
                    raise ValueError(tr("A pasta contém nomes de textura no formato esperado, mas nenhum PNG ou DDS válido nos formatos BC1, BC2, BC3 ou BC7."))
                cached = state.get("cache")
                cache_file = self.map_path(cached)
                if cache_file is None or not cache_file.is_file():
                    cached = None
                if pcsx2_dumps is None and cached and cached.get("folder") == str(folder):
                    pcsx2_dumps = self.absolute_path(cached.get("dumps"))
                dumps = Path(pcsx2_dumps).resolve() if pcsx2_dumps else None
                matches, report, key, dumps = prepare_pcsx2(folder, self.exports, dumps, self.dimensions, cached)
                cache = (self.write_map(folder, matches, report, "pcsx2", key=key, dumps=str(dumps))
                         if matches is not None else cached)
                mapped = True

        state.update(pack=str(folder), mapped=mapped)
        if mapped:
            state["cache"] = cache
        self.save(state)

    def write_map(self, folder, matches, report, kind, **metadata):
        if not report["matched"]:
            raise ValueError(tr("Nenhuma textura foi adaptada. {report}").format(report=report_text(report)))
        payload = encode_map(matches).encode("utf-8")
        digest = hashlib.sha256(payload).hexdigest()
        self.maps.mkdir(parents=True, exist_ok=True)
        pending = None
        try:
            with tempfile.NamedTemporaryFile(dir=self.maps, delete=False) as stream:
                pending = Path(stream.name)
                stream.write(payload)
            pending.replace(self.maps / f"{digest}.tsv")
        finally:
            if pending is not None:
                pending.unlink(missing_ok=True)
        return {"folder": str(folder), "map": digest, "format": kind, "report": report, **metadata}

    def active_cache(self, state):
        cache = state.get("cache") if state.get("mapped") is True else None
        return cache if isinstance(cache, dict) and cache.get("folder") == state.get("pack") else None

    def exportable_map(self, state):
        cache = self.active_cache(state)
        if cache and cache.get("format") == "pcsx2":
            path = self.map_path(cache)
            if path is not None and path.is_file():
                return path
        return None

    def export_map(self, destination):
        state = self.state()
        path = self.exportable_map(state)
        invalid = tr("O mapa do PCSX2 está indisponível. Importe o pacote novamente.")
        if path is None:
            raise ValueError(invalid)
        with path.open("rb") as stream:
            payload = stream.read(MAX_MAP_BYTES + 1)
        header = MAP_HEADER.encode("utf-8")
        if (len(payload) > MAX_MAP_BYTES or not payload.startswith(header)
                or hashlib.sha256(payload).hexdigest() != path.stem):
            raise ValueError(invalid)
        textures = {}
        for line in payload[len(header):].decode("utf-8").split("\n")[:-1]:
            native_id, relative = line.split("\t", 1)
            textures.setdefault(native_id, []).append(relative)
        document = dict(version=2, serial="SCUS-97472", alpha="gs", textures=textures)
        encoded = json.dumps(document, ensure_ascii=False, indent=2) + "\n"
        if len(encoded.replace("\n", linesep).encode("utf-8")) > MAX_MAP_BYTES:
            raise ValueError(tr("O manifesto de texturas é grande demais."))
        from model import atomic_text
        atomic_text(Path(destination), encoded)

    def set_export(self, enabled):
        state = self.state()
        if enabled:
            self.exports.mkdir(parents=True, exist_ok=True)
        state["export"] = bool(enabled)
        self.save(state)

    def save(self, state):
        from model import atomic_json
        atomic_json(self.config, state)

    def environment(self, selection=None, *, supported=True):
        pack, export = self.preferences() if selection is None else selection
        export = supported and export
        if export:
            self.exports.mkdir(parents=True, exist_ok=True)
        state = self.state()
        cache = self.active_cache(state) if supported and str(pack) == state.get("pack") else None
        map_path = self.map_path(cache)
        # A missing adapter must fall back to disc textures, even with a valid pack directory.
        needs_map = state.get("mapped") is True and str(pack) == state.get("pack")
        active = supported and pack and pack.is_dir() and (not needs_map or map_path and map_path.is_file())
        return {
            "SOTC_TEXTURE_MOD_DIR": str(pack) if active else "",
            "SOTC_TEXTURE_MOD_MAP": str(map_path) if active and map_path else "",
            "SOTC_TEXTURE_MOD_ALPHA": "gs" if active and cache and (cache.get("format") == "pcsx2" or cache.get("alpha") == "gs") else "",
            "SOTC_TEXTURE_EXPORT_DIR": str(self.exports) if export else "",
        }
