"""Reconstruct the XFF images used for preparation of the verified USA disc."""

from collections import defaultdict
import json
from pathlib import Path
import struct
import sys

from modimage import ModuleImage, RAM_MASK
from xff import R_MIPS_26, R_MIPS_32, R_MIPS_HI16, R_MIPS_LO16, SHN_ABS, Xff

if sys.platform == "android":
    from _sha2 import sha256
else:
    from hashlib import sha256


MODULES = ("KERNEL", "MANAGER", "GAMECORE")
WORD = struct.Struct("<I")


def require(condition, message):
    if not condition:
        raise ValueError(message)


def verified_bytes(path, expected):
    data = path.read_bytes()
    require(sha256(data).hexdigest() == expected, f"{path.name}: unsupported disc revision")
    return data


def resolve_symbols(xff, addresses, exports, undefined):
    resolved = []
    expected_imports = {sym.index for sym in xff.symbols if sym.shndx == 0 and sym.index != 0}
    require(set(xff.imports) == expected_imports and len(xff.imports) == len(expected_imports),
            f"{xff.path.name}: unsupported import table")
    for symbol in xff.symbols:
        if symbol.shndx == 0:
            choices = exports.get(symbol.name, ())
            require(len(choices) <= 1, f"{xff.path.name}: ambiguous import at symbol {symbol.index}")
            address = next(iter(choices), undefined)
        elif symbol.shndx == SHN_ABS:
            address = symbol.value
        elif symbol.shndx in addresses:
            address = addresses[symbol.shndx] + symbol.value
        elif (symbol.type == 3 and not symbol.name and not symbol.size and not symbol.value
              and symbol.shndx == len(addresses)):
            # KERNEL's unnamed section sentinel points just beyond its section table.
            address = 0
        else:
            raise ValueError(f"{xff.path.name}: cannot resolve symbol {symbol.index}")
        require(0 <= address <= 0xFFFFFFFF, f"{xff.path.name}: symbol address overflows")
        resolved.append(address)
    return resolved


def relocate(xff, symbols, contents):
    for table in xff.reloc_tables:
        require(table.type == 9 and table.sect in contents, f"{xff.path.name}: unsupported relocation table")
        original = xff.section_bytes(xff.sections[table.sect])
        relocated = contents[table.sect]
        pending_high = defaultdict(list)
        for reloc in table.relocs:
            require(0 <= reloc.offset <= len(original) - WORD.size and 0 <= reloc.sym < len(symbols),
                    f"{xff.path.name}: relocation exceeds section or symbol table")
            word = WORD.unpack_from(original, reloc.offset)[0]
            require(word == reloc.addend, f"{xff.path.name}: relocation addend differs from source word")
            address = symbols[reloc.sym]
            if reloc.type == R_MIPS_32:
                patched = (word + address) & 0xFFFFFFFF
            elif reloc.type == R_MIPS_26:
                require(address % 4 == 0, f"{xff.path.name}: unaligned jump target")
                patched = (word & 0xFC000000) | (((word & 0x03FFFFFF) + (address >> 2)) & 0x03FFFFFF)
            elif reloc.type == R_MIPS_HI16:
                pending_high[reloc.sym].append((reloc.offset, word))
                continue
            elif reloc.type == R_MIPS_LO16:
                low = word & 0xFFFF
                signed_low = low - 0x10000 if low & 0x8000 else low
                patched = (word & 0xFFFF0000) | ((address + signed_low) & 0xFFFF)
                # A LO16 provides the signed low addend for outstanding HI16
                # relocations of the same symbol in this table.
                for offset, high in pending_high.pop(reloc.sym, ()):
                    value = address + ((high & 0xFFFF) << 16) + signed_low
                    WORD.pack_into(relocated, offset, (high & 0xFFFF0000) | (((value + 0x8000) >> 16) & 0xFFFF))
            else:
                raise ValueError(f"{xff.path.name}: unsupported relocation {reloc.type}")
            WORD.pack_into(relocated, reloc.offset, patched)
        require(not pending_high, f"{xff.path.name}: unpaired HI16 relocations")


def reconstruct(path, recipe, exports):
    xff = Xff(path, data=verified_bytes(path, recipe["sha256"]))
    overrides = {int(index): int(value, 0) for index, value in recipe["section_addresses"].items()}
    require(set(overrides) <= set(range(len(xff.sections))), f"{path.name}: no such section")
    addresses = {section.index: overrides.get(section.index, section.mem_pt) for section in xff.sections}
    header = int(recipe["header_address"], 0)
    undefined = int(recipe["undefined_address"], 0)
    require(header % 16 == 0 and 0 < header <= RAM_MASK - len(xff.data)
            and undefined % 4 == 0 and 0 < undefined <= RAM_MASK, f"{path.name}: invalid module layout")
    contents = {}
    for section in xff.sections:
        address = addresses[section.index]
        require(0 <= address <= RAM_MASK and (not address or address + section.size <= RAM_MASK + 1),
                f"{path.name}: section exceeds guest RAM")
        if address and section.size and section.type != 8:
            data = xff.section_bytes(section)
            require(len(data) == section.size, f"{path.name}: truncated section")
            contents[section.index] = bytearray(data)

    symbols = resolve_symbols(xff, addresses, exports, undefined)
    symbol_hash = sha256(b"".join(WORD.pack(address) for address in symbols)).hexdigest()
    require(symbol_hash == recipe["symbol_addresses_sha256"], f"{path.name}: resolved symbol table differs")
    relocate(xff, symbols, contents)

    def read_section(section, address):
        return bytes(contents[section.index])

    image = ModuleImage(path, xff, header, addresses, symbols, read_section)
    for section in image.sections:
        require(section.addr, f"{path.name}: missing loaded section address")
    section_hashes = {section.name: sha256(section.data).hexdigest()
                      for section in image.sections if section.data is not None}
    require(section_hashes == recipe["section_sha256"], f"{path.name}: relocated section differs")
    for symbol, address in image.symbols:
        if symbol.shndx != 0 and symbol.bind and symbol.name:
            exports[symbol.name].add(address)
    return image


def prepare_images(disc, profile_path):
    profile = json.loads(Path(profile_path).read_text(encoding="utf-8"))
    require(profile.get("version") == 1 and set(profile["modules"]) == set(MODULES),
            "Unsupported static XFF preparation profile")
    verified_bytes(disc / "SCUS_974.72", profile["boot_sha256"])
    exports = defaultdict(set)
    images = [reconstruct(disc / (name + ".XFF"), profile["modules"][name], exports) for name in MODULES]
    return images, profile["gamecore_elf_sha256"]
