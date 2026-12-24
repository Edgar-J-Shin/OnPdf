#!/usr/bin/env python3
"""성능 측정용 도면 PDF 를 만든다 (#374). 파일이 커서 저장소에 커밋하지 않는다 — `onpdf_cli bench` 입력.

사용법:
    python3 testdata/gen/make_bench_drawing.py out.pdf                          # A1 1쪽, 선 20만 개
    python3 testdata/gen/make_bench_drawing.py out.pdf --pages 40 --lines 60000 # 여러 쪽 (저장 측정)

표준 라이브러리만 쓰고 난수 씨앗이 고정이라 같은 옵션이면 같은 내용이다.
"""

from __future__ import annotations

import argparse
import random
import zlib
from pathlib import Path

WIDTH, HEIGHT = 1683.78, 2383.94  # A1 세로 (pt)


def page_content(rng: random.Random, lines: int, texts: int) -> bytes:
    ops = ["0.3 w"]
    for _ in range(lines):
        x, y = rng.random() * (WIDTH - 40), rng.random() * (HEIGHT - 40)
        dx, dy = (rng.random() - 0.5) * 40, (rng.random() - 0.5) * 40
        ops.append(f"{x:.2f} {y:.2f} m {x + dx:.2f} {y + dy:.2f} l S")
    for i in range(texts):
        x, y = rng.random() * (WIDTH - 80), rng.random() * (HEIGHT - 20)
        ops.append(f"BT /F1 8 Tf {x:.2f} {y:.2f} Td (DWG-{i:05d} REV A) Tj ET")
    return "\n".join(ops).encode("ascii")


def build(pages: int, lines: int, texts: int) -> bytes:
    rng = random.Random(1)
    # 1 카탈로그, 2 쪽 트리, 3 글꼴, 이후 쪽마다 (쪽, 콘텐츠)
    kids = " ".join(f"{4 + 2 * i} 0 R" for i in range(pages))
    objects = [
        b"<< /Type /Catalog /Pages 2 0 R >>",
        f"<< /Type /Pages /Kids [{kids}] /Count {pages} >>".encode("ascii"),
        b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>",
    ]
    for i in range(pages):
        objects.append(
            f"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 {WIDTH} {HEIGHT}] /Contents {5 + 2 * i} 0 R "
            "/Resources << /Font << /F1 3 0 R >> >> >>".encode("ascii"))
        data = zlib.compress(page_content(rng, lines, texts), 6)
        objects.append(f"<< /Filter /FlateDecode /Length {len(data)} >>\nstream\n".encode("ascii") + data +
                       b"\nendstream")
    out = bytearray(b"%PDF-1.7\n")
    offsets = []
    for number, body in enumerate(objects, 1):
        offsets.append(len(out))
        out += f"{number} 0 obj\n".encode("ascii") + body + b"\nendobj\n"
    xref = len(out)
    out += f"xref\n0 {len(objects) + 1}\n0000000000 65535 f \n".encode("ascii")
    out += b"".join(f"{offset:010d} 00000 n \n".encode("ascii") for offset in offsets)
    out += (f"trailer\n<< /Size {len(objects) + 1} /Root 1 0 R >>\nstartxref\n{xref}\n%%EOF\n").encode("ascii")
    return bytes(out)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("output", type=Path)
    parser.add_argument("--pages", type=int, default=1)
    parser.add_argument("--lines", type=int, default=200_000, help="쪽마다 선 수")
    parser.add_argument("--texts", type=int, default=5_000, help="쪽마다 글 수")
    args = parser.parse_args()
    if args.pages < 1 or args.lines < 0 or args.texts < 0:
        parser.error("pages must be >= 1, lines and texts >= 0")
    data = build(args.pages, args.lines, args.texts)
    args.output.write_bytes(data)
    print(f"{args.output} ({len(data):,} bytes)")


if __name__ == "__main__":
    main()
