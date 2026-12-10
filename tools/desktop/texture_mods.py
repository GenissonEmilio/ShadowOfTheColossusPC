"""Persist the selected native texture pack and optional PNG export."""
from pathlib import Path
import json
import re
import struct

from language import translate as tr

TEXTURE_NAME = re.compile(r"[0-9a-f]{16}\.(?:png|dds)")
PNG_HEADER = b"\x89PNG\r\n\x1a\n\x00\x00\x00\x0dIHDR"
MAX_DIMENSION = 4096
MAX_IMAGE_BYTES = 64 * 1024 * 1024


def supported_dds(header, size):
    """Check the same 2D BC formats and mip lengths as the native loader."""
    if len(header) < 128 or not header.startswith(b"DDS "):
        return False
    length, _, height, width, _, depth, levels = struct.unpack_from("<7I", header, 4)
    pixel_format, pixel_flags, four_cc = struct.unpack_from("<II4s", header, 76)
    caps2, = struct.unpack_from("<I", header, 112)
    levels = max(1, levels)
    if (length != 124 or pixel_format != 32 or not pixel_flags & 4 or caps2 or depth > 1
            or not (0 < width <= MAX_DIMENSION and 0 < height <= MAX_DIMENSION)
            or levels > max(width, height).bit_length()):
        return False
    payload = size - 128
    if four_cc == b"DX10" and len(header) >= 148:
        dxgi, dimension, misc, array_size, alpha = struct.unpack_from("<5I", header, 128)
        if dimension != 3 or misc & 4 or array_size != 1 or alpha not in (0, 1, 3):
            return False
        block_bytes = {71: 8, 72: 8, 74: 16, 75: 16, 77: 16, 78: 16, 98: 16, 99: 16}.get(dxgi)
        payload -= 20
    else:
        block_bytes = {b"DXT1": 8, b"DXT3": 16, b"DXT5": 16}.get(four_cc)
    if block_bytes is None:
        return False
    for _ in range(levels):
        payload -= ((width + 3) // 4) * ((height + 3) // 4) * block_bytes
        width, height = max(1, width // 2), max(1, height // 2)
    return payload >= 0


class TextureMods:
    def __init__(self, library):
        self.config = library.directory / "texture-mods.json"
        self.exports = library.directory / "textures" / "exported"

    def preferences(self):
        try:
            state = json.loads(self.config.read_text(encoding="utf-8"))
        except (OSError, ValueError):
            state = {}
        if not isinstance(state, dict):
            state = {}
        pack = state.get("pack")
        path = Path(pack) if isinstance(pack, str) and pack and "\0" not in pack else None
        return (path if path and path.is_absolute() else None), state.get("export") is True

    @staticmethod
    def is_texture(path):
        try:
            size = path.stat().st_size
            if not 33 <= size <= MAX_IMAGE_BYTES:
                return False
            with path.open("rb") as stream:
                header = stream.read(148 if path.suffix == ".dds" else 24)
        except OSError:
            return False
        if path.suffix == ".dds":
            return supported_dds(header, size)
        if len(header) != 24 or not header.startswith(PNG_HEADER):
            return False
        width, height = struct.unpack(">II", header[16:])
        return 0 < width <= MAX_DIMENSION and 0 < height <= MAX_DIMENSION

    def set_pack(self, folder):
        if folder is not None:
            folder = Path(folder).resolve(strict=True)
            if not folder.is_dir():
                raise ValueError(tr("Selecione a pasta que contém os arquivos de textura."))
            named = False
            for path in folder.iterdir():
                if TEXTURE_NAME.fullmatch(path.name) and path.is_file():
                    named = True
                    if self.is_texture(path):
                        break
            else:
                if named:
                    raise ValueError(tr("A pasta contém nomes de textura no formato esperado, mas nenhum PNG ou DDS válido nos formatos BC1, BC2, BC3 ou BC7."))
                raise ValueError(tr("Nenhum PNG ou DDS com identificador de 16 dígitos hexadecimais minúsculos foi encontrado nesta pasta. Use os nomes dos PNGs exportados pelo port. Pacotes do PCSX2 usam outros identificadores e precisam de adaptação."))
        _, export = self.preferences()
        self.save(folder, export)

    def set_export(self, enabled):
        pack, _ = self.preferences()
        if enabled:
            self.exports.mkdir(parents=True, exist_ok=True)
        self.save(pack, bool(enabled))

    def save(self, pack, export):
        from model import atomic_json
        atomic_json(self.config, {"pack": str(pack) if pack else None, "export": export})

    def environment(self, selection=None, *, supported=True):
        pack, export = self.preferences() if selection is None else selection
        export = supported and export
        if export:
            self.exports.mkdir(parents=True, exist_ok=True)
        return {
            "SOTC_TEXTURE_MOD_DIR": str(pack) if supported and pack and pack.is_dir() else "",
            "SOTC_TEXTURE_EXPORT_DIR": str(self.exports) if export else "",
        }
