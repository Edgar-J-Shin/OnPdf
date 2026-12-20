#!/usr/bin/env python3
"""arm64·x64 로 따로 만든 OnPdf.app 두 개를 universal 번들 하나로 합친다 (#360 Mac App Store — pkg 는 하나).

사용법: macos_universal.py <arm64 .app> <x64 .app> <출력 .app>

- Mach-O 파일(매직 바이트로 판별)은 `lipo -create` 로 합친다
- 그 밖의 파일은 바이트가 같아야 하고, 심볼릭 링크는 대상이 같아야 한다
- 한쪽에만 있는 항목이 있으면 실패한다 (조용히 한 아키텍처만 남기지 않는다)
- 코드 서명 산출물(`_CodeSignature/`, `CodeResources`)은 버린다 — 아키텍처마다 다르고, 합친 번들은
  어차피 다시 서명한다(lipo 결과의 옛 서명도 무효)
표준 라이브러리 + lipo 만 쓴다.
"""

from __future__ import annotations

import filecmp
import os
import shutil
import subprocess
import sys
from pathlib import Path

MACHO_MAGICS = {
    b"\xfe\xed\xfa\xce", b"\xce\xfa\xed\xfe",  # 32비트
    b"\xfe\xed\xfa\xcf", b"\xcf\xfa\xed\xfe",  # 64비트
    b"\xca\xfe\xba\xbe", b"\xbe\xba\xfe\xca",  # fat
}


def is_macho(path: Path) -> bool:
    with path.open("rb") as f:
        return f.read(4) in MACHO_MAGICS


SIGNATURE_PARTS = {"_CodeSignature", "CodeResources"}


def entries(root: Path) -> dict[str, Path]:
    out: dict[str, Path] = {}
    for dirpath, dirnames, filenames in os.walk(root, followlinks=False):
        dirnames[:] = [d for d in dirnames if d not in SIGNATURE_PARTS]
        base = Path(dirpath)
        for name in dirnames + filenames:
            if name in SIGNATURE_PARTS:
                continue
            p = base / name
            out[str(p.relative_to(root))] = p
    return out


def merge(arm: Path, x64: Path, out: Path) -> list[str]:
    errors: list[str] = []
    a, b = entries(arm), entries(x64)
    for rel in sorted(set(a) ^ set(b)):
        errors.append(f"only in {'arm64' if rel in a else 'x64'}: {rel}")
    if errors:
        return errors
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True)
    merged = 0
    for rel in sorted(a):
        pa, pb, po = a[rel], b[rel], out / rel
        if pa.is_symlink() or pb.is_symlink():
            if not (pa.is_symlink() and pb.is_symlink()) or os.readlink(pa) != os.readlink(pb):
                errors.append(f"symlink differs: {rel}")
                continue
            po.parent.mkdir(parents=True, exist_ok=True)
            os.symlink(os.readlink(pa), po)
        elif pa.is_dir():
            po.mkdir(parents=True, exist_ok=True)
        elif is_macho(pa):
            po.parent.mkdir(parents=True, exist_ok=True)
            subprocess.run(["lipo", "-create", str(pa), str(pb), "-output", str(po)], check=True)
            shutil.copymode(pa, po)
            merged += 1
        else:
            if not filecmp.cmp(pa, pb, shallow=False):
                errors.append(f"file differs: {rel}")
                continue
            po.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(pa, po)
    print(f"merged {merged} Mach-O files into {out}")
    return errors


def main() -> int:
    if len(sys.argv) != 4:
        print(__doc__)
        return 2
    errors = merge(Path(sys.argv[1]), Path(sys.argv[2]), Path(sys.argv[3]))
    for e in errors:
        print(f"::error::{e}")
    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main())
