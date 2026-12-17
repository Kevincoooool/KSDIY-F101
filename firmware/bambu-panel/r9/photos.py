"""Generate the R9 SDK photo header from local Bambu Studio profiles."""
from pathlib import Path
import sys

profiles, output = map(Path, sys.argv[1:])
lines = ["#pragma once", "#include <stdint.h>"]
for model in ("H3C", "X2D", "P3C"):
    data = (profiles / f"Bambu Lab {model}_cover.png").read_bytes()
    if not data.startswith(b"\x89PNG\r\n\x1a\n") or len(data) > 192 * 1024:
        raise ValueError(f"Invalid cover for {model}")
    lines.append(f"static const uint8_t bambu_photo_{model.lower()}[] = {{")
    for offset in range(0, len(data), 16):
        lines.append("    " + ", ".join(map(str, data[offset:offset + 16])) + ",")
    lines.append("};")
output.write_text("\n".join(lines) + "\n")
