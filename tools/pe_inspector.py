#!/usr/bin/env python3
"""
PE32+ & Xbox Series GDK Binary Inspector.

Parses PE32+ headers, sections, standard & delay-loaded import tables,
exported symbols (such as D3D12SDKVersion / D3D12SDKPath), and scans
sections for DXBC / DXIL / AMD RDNA2 shader signatures so you can see
every runtime dependency before running under the translation layer.
"""

from __future__ import annotations

import argparse
import json
import struct
import sys
from pathlib import Path
from typing import Any


XBOX_GDK_DLLS = {
    "xgameruntime.dll": "Xbox GDK runtime (XGameRuntime, XTaskQueue, XUser, XPackage)",
    "d3d12_xs.dll": "Xbox Series DirectX 12 console extensions",
    "d3d12.dll": "PC DirectX 12 loader",
    "d3d12core.dll": "DirectX 12 Agility SDK core runtime",
    "dxgi.dll": "DirectX Graphics Infrastructure (adapters, swapchains)",
    "dstorage.dll": "DirectStorage GPU asset streaming",
    "dstoragecore.dll": "DirectStorage decompression core",
    "gameinput.dll": "Microsoft GameInput API",
    "xinput1_4.dll": "XInput controller API",
    "xinput9_1_0.dll": "Legacy XInput controller API",
    "xaudio2_9.dll": "XAudio2 spatial/audio engine",
    "xaudio2_9redist.dll": "XAudio2 redistributable",
    "xmem.dll": "Xbox memory allocation helpers",
    "ws2_32.dll": "WinSock2 networking",
}


class PEInspector:
    """Minimal zero-dependency PE32+ parser for Windows and Xbox GDK binaries."""

    def __init__(self, path: Path) -> None:
        self.path = path
        self.data = path.read_bytes()
        self.sections: list[dict[str, Any]] = []
        self.is_pe32_plus = False
        self.image_base = 0
        self.data_dirs: list[tuple[int, int]] = []

    def rva_to_offset(self, rva: int) -> int | None:
        """Convert a Relative Virtual Address (RVA) to a raw file offset."""
        for sec in self.sections:
            vaddr = sec["virtual_address"]
            span = max(sec["virtual_size"], sec["raw_size"])
            if vaddr <= rva < vaddr + span:
                off = sec["raw_offset"] + (rva - vaddr)
                return off if off < len(self.data) else None
        return rva if rva < len(self.data) else None

    def read_cstring(self, offset: int, max_len: int = 512) -> str:
        end = self.data.find(b"\x00", offset, min(len(self.data), offset + max_len))
        if end == -1:
            end = min(len(self.data), offset + max_len)
        return self.data[offset:end].decode("ascii", errors="replace")

    def parse(self) -> dict[str, Any]:
        if len(self.data) < 0x100 or self.data[:2] != b"MZ":
            raise ValueError(f"{self.path} is not a valid MZ/PE executable")

        pe_off = struct.unpack_from("<I", self.data, 0x3C)[0]
        if self.data[pe_off : pe_off + 4] != b"PE\x00\x00":
            raise ValueError(f"{self.path} missing PE signature")

        coff_off = pe_off + 4
        machine, num_sections, timestamp, _, _, opt_size, characteristics = struct.unpack_from(
            "<HHIIIHH", self.data, coff_off
        )
        opt_off = coff_off + 20
        magic = struct.unpack_from("<H", self.data, opt_off)[0]
        self.is_pe32_plus = magic == 0x20B
        if not self.is_pe32_plus:
            raise ValueError(f"Only PE32+ (64-bit) is supported; got magic 0x{magic:x}")

        subsystem = struct.unpack_from("<H", self.data, opt_off + 68)[0]
        self.image_base = struct.unpack_from("<Q", self.data, opt_off + 24)[0]
        num_rva_sizes = struct.unpack_from("<I", self.data, opt_off + 108)[0]
        dd_off = opt_off + 112
        self.data_dirs = [
            struct.unpack_from("<II", self.data, dd_off + i * 8)
            for i in range(min(num_rva_sizes, 16))
        ]

        sec_off = opt_off + opt_size
        for i in range(num_sections):
            s = sec_off + i * 40
            raw_name = self.data[s : s + 8].split(b"\x00", 1)[0].decode("ascii", errors="replace")
            vsize, vaddr, rsize, roff = struct.unpack_from("<IIII", self.data, s + 8)
            sec_chars = struct.unpack_from("<I", self.data, s + 36)[0]
            self.sections.append(
                {
                    "name": raw_name,
                    "virtual_address": vaddr,
                    "virtual_size": vsize,
                    "raw_offset": roff,
                    "raw_size": rsize,
                    "characteristics": f"0x{sec_chars:08x}",
                }
            )

        imports = self._parse_imports()
        delay_imports = self._parse_delay_imports()
        exports = self._parse_exports()
        shader_hits = self._scan_shaders()

        all_dlls = sorted({d["dll"].lower() for d in imports + delay_imports})
        gdk_matches = {dll: XBOX_GDK_DLLS[dll] for dll in all_dlls if dll in XBOX_GDK_DLLS}

        return {
            "file": str(self.path),
            "size_bytes": len(self.data),
            "machine": f"0x{machine:04x}" + (" (x86_64)" if machine == 0x8664 else ""),
            "subsystem": subsystem,
            "image_base": f"0x{self.image_base:016x}",
            "is_xbox_gdk_candidate": any(
                k in gdk_matches for k in ("xgameruntime.dll", "d3d12_xs.dll", "dstorage.dll")
            ),
            "sections": self.sections,
            "exports": exports,
            "matched_translation_dlls": gdk_matches,
            "imports": imports,
            "delay_imports": delay_imports,
            "shader_signatures": shader_hits,
        }

    def _parse_thunk_list(self, thunk_rva: int) -> list[str]:
        funcs: list[str] = []
        off = self.rva_to_offset(thunk_rva)
        if off is None:
            return funcs
        while off + 8 <= len(self.data):
            val = struct.unpack_from("<Q", self.data, off)[0]
            if val == 0:
                break
            if val & (1 << 63):
                funcs.append(f"Ordinal#{val & 0xFFFF}")
            else:
                hint_off = self.rva_to_offset(val & 0x7FFFFFFF)
                if hint_off is not None and hint_off + 2 < len(self.data):
                    funcs.append(self.read_cstring(hint_off + 2))
            off += 8
        return funcs

    def _parse_imports(self) -> list[dict[str, Any]]:
        if len(self.data_dirs) <= 1 or self.data_dirs[1][0] == 0:
            return []
        off = self.rva_to_offset(self.data_dirs[1][0])
        if off is None:
            return []
        out: list[dict[str, Any]] = []
        while off + 20 <= len(self.data):
            ilt_rva, _, _, name_rva, iat_rva = struct.unpack_from("<IIIII", self.data, off)
            if name_rva == 0:
                break
            name_off = self.rva_to_offset(name_rva)
            dll_name = self.read_cstring(name_off) if name_off is not None else "<unknown>"
            funcs = self._parse_thunk_list(ilt_rva or iat_rva)
            out.append({"dll": dll_name, "function_count": len(funcs), "functions": funcs})
            off += 20
        return out

    def _parse_delay_imports(self) -> list[dict[str, Any]]:
        if len(self.data_dirs) <= 13 or self.data_dirs[13][0] == 0:
            return []
        off = self.rva_to_offset(self.data_dirs[13][0])
        if off is None:
            return []
        out: list[dict[str, Any]] = []
        while off + 32 <= len(self.data):
            attrs, name_rva, _, _, int_rva, _, _, _ = struct.unpack_from("<IIIIIIII", self.data, off)
            if name_rva == 0 and attrs == 0:
                break
            name_off = self.rva_to_offset(name_rva)
            dll_name = self.read_cstring(name_off) if name_off is not None else "<unknown>"
            funcs = self._parse_thunk_list(int_rva)
            out.append({"dll": dll_name, "function_count": len(funcs), "functions": funcs})
            off += 32
        return out

    def _parse_exports(self) -> list[str]:
        if not self.data_dirs or self.data_dirs[0][0] == 0:
            return []
        off = self.rva_to_offset(self.data_dirs[0][0])
        if off is None or off + 40 > len(self.data):
            return []
        _, _, _, _, _, _, num_names, _, names_rva, _ = struct.unpack_from("<IIHHIIIIII", self.data, off)
        names_off = self.rva_to_offset(names_rva)
        if names_off is None:
            return []
        exports: list[str] = []
        for i in range(min(num_names, 4096)):
            rva = struct.unpack_from("<I", self.data, names_off + i * 4)[0]
            noff = self.rva_to_offset(rva)
            if noff is not None:
                exports.append(self.read_cstring(noff))
        return exports

    def _scan_shaders(self) -> dict[str, int]:
        dxbc_count = self.data.count(b"DXBC")
        dxil_count = self.data.count(b"DXIL")
        # RDNA2 s_endpgm encoding: 0xBF810000 (little-endian: 00 00 81 BF)
        rdna2_endpgm_count = self.data.count(b"\x00\x00\x81\xbf")
        return {
            "DXBC_containers": dxbc_count,
            "DXIL_headers": dxil_count,
            "RDNA2_s_endpgm_markers": rdna2_endpgm_count,
        }


def main() -> int:
    parser = argparse.ArgumentParser(description="Inspect PE32+ / Xbox Series GDK executables.")
    parser.add_argument("binary", type=Path, help="Path to .exe or .dll")
    parser.add_argument("--json", action="store_true", help="Emit JSON report")
    args = parser.parse_args()

    report = PEInspector(args.binary).parse()
    if args.json:
        print(json.dumps(report, indent=2))
        return 0

    print(f"File:        {report['file']} ({report['size_bytes']} bytes)")
    print(f"Arch:        {report['machine']} | Base: {report['image_base']}")
    print(f"Xbox GDK:    {report['is_xbox_gdk_candidate']}")
    print(f"Shaders:     {report['shader_signatures']}")
    if report["exports"]:
        print(f"Exports ({len(report['exports'])}): {', '.join(report['exports'][:15])}")
    print("\nMatched Shim/Translation DLLs:")
    for dll, desc in report["matched_translation_dlls"].items():
        print(f"  - {dll}: {desc}")
    print("\nAll Imports:")
    for imp in report["imports"]:
        sample = ", ".join(imp["functions"][:6])
        more = f" (+{imp['function_count'] - 6} more)" if imp["function_count"] > 6 else ""
        print(f"  - {imp['dll']} [{imp['function_count']}]: {sample}{more}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
