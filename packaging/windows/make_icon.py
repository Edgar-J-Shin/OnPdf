#!/usr/bin/env python3
"""OnPdf 앱 아이콘 생성기 (#99). 표준 라이브러리만 쓰고 결정적이다(난수 없음).

    python3 packaging/windows/make_icon.py app/onpdf.ico [--icns app/onpdf.icns] [--png out-dir]

디자인(#370): macOS 아이콘 격자의 흰 둥근 사각형(그림자) 위에 분홍 그라데이션 선으로 그린 문서 —
왼쪽은 둥근 모서리, 오른쪽 위는 접힌 모서리 S 곡선, 오른쪽 아래는 펜 끝 점으로 끝난다(쓰는 중인 문서).
3072px 로 그린 뒤 박스 평균으로 16~1024 를 만들고(안티앨리어싱), ICO 에는 16~256 을 PNG 항목으로 담는다
(Windows Vista+). --icns 는 macOS 번들 아이콘(PNG 항목 icp4~ic09 + 레티나 ic11~ic14·ic10, 16~1024 —
App Store 검증은 512pt@2x 인 ic10(1024px)을 요구한다, #368)을 쓴다.
--png 를 주면 크기별 PNG 도 쓴다.
"""

from __future__ import annotations

import struct
import sys
import zlib
from pathlib import Path

BASE = 3072  # 모든 크기의 정수 배수 (24 와 1024 의 최소공배수)
SIZES = (16, 24, 32, 48, 64, 128, 256, 512, 1024)
ICO_SIZES = (16, 24, 32, 48, 64, 128, 256)
# macOS .icns: 타입 → 픽셀 크기 (PNG 항목, macOS 10.7+). ic11~ic14 는 @2x 변형이라 같은 PNG 를 쓴다
ICNS_TYPES = ((b"icp4", 16), (b"icp5", 32), (b"icp6", 64), (b"ic07", 128), (b"ic08", 256), (b"ic09", 512),
              (b"ic11", 32), (b"ic12", 64), (b"ic13", 256), (b"ic14", 512), (b"ic10", 1024))

# 색 (sRGB)
STROKE_TOP = (238, 114, 152)  # 선 그라데이션 위
STROKE_BOTTOM = (228, 56, 99)  # 선 그라데이션 아래
DOT = (232, 60, 88)  # 펜 끝 점
TILE_TOP = (255, 255, 255)
TILE_BOTTOM = (245, 245, 248)

# macOS 아이콘 격자 (1024 기준): 몸체 824×824 를 가운데, 모서리 반지름 185, 그림자 아래 10·흐림 28
TILE = (100 / 1024, 100 / 1024, 924 / 1024, 924 / 1024, 185 / 1024)
SHADOW_DY, SHADOW_BLUR, SHADOW_ALPHA = 10 / 1024, 28 / 1024, 0.20

# 문서 선 (캔버스 비율): 왼쪽 위·아래는 둥근 모서리, 오른쪽 위는 접힌 모서리를 S 곡선으로,
# 오른쪽 아래는 곡선으로 올라가 펜 끝 점에서 끝난다. 오른쪽 변은 비워 둔다(쓰는 중인 문서)
STROKE_W = 0.09
DOT_C, DOT_R = (0.752, 0.668), 0.066
DOT_GAP = 0.016  # 점 둘레 몸체색 틈 (선과 점을 떼어 보이게)
_L, _T, _B, _RC = 0.245, 0.267, 0.747, 0.105
PATH = [  # (시작, 제어1, 제어2, 끝) 3차 베지어 또는 (시작, 끝) 선분
    ((0.724, 0.505), (0.712, 0.43), (0.665, 0.39), (0.605, 0.352)),
    ((0.605, 0.352), (0.55, 0.316), (0.53, 0.267), (0.44, 0.267)),
    ((0.44, 0.267), (_L + _RC, _T)),
    ((_L + _RC, _T), (_L + _RC * 0.45, _T), (_L, _T + _RC * 0.45), (_L, _T + _RC)),
    ((_L, _T + _RC), (_L, _B - _RC)),
    ((_L, _B - _RC), (_L, _B - _RC * 0.45), (_L + _RC * 0.45, _B), (_L + _RC, _B)),
    ((_L + _RC, _B), (0.60, _B)),
    ((0.60, _B), (0.668, _B), (0.705, 0.735), (0.74, 0.69)),
]


def _lerp(a: tuple, b: tuple, t: float) -> tuple:
    return tuple(round(x + (y - x) * t) for x, y in zip(a, b))


def _path_points(step: float) -> list[tuple[float, float]]:
    """경로를 step(비율) 이하 간격의 점으로"""
    pts = []
    for seg in PATH:
        if len(seg) == 2:
            (x0, y0), (x1, y1) = seg
            n = max(1, int(((x1 - x0) ** 2 + (y1 - y0) ** 2) ** 0.5 / step) + 1)
            pts += [(x0 + (x1 - x0) * i / n, y0 + (y1 - y0) * i / n) for i in range(n + 1)]
            continue
        p0, p1, p2, p3 = seg
        approx = sum(((b[0] - a[0]) ** 2 + (b[1] - a[1]) ** 2) ** 0.5 for a, b in ((p0, p1), (p1, p2), (p2, p3)))
        n = max(1, int(approx / step) + 1)
        for i in range(n + 1):
            t = i / n
            u = 1 - t
            pts.append(tuple(u**3 * p0[k] + 3 * u * u * t * p1[k] + 3 * u * t * t * p2[k] + t**3 * p3[k] for k in (0, 1)))
    return pts


def _rrect_dist(x: float, y: float, x0: float, y0: float, x1: float, y1: float, r: float) -> float:
    """둥근 사각형까지 거리 (안쪽이면 음수)"""
    qx = abs(x - (x0 + x1) / 2) - ((x1 - x0) / 2 - r)
    qy = abs(y - (y0 + y1) / 2) - ((y1 - y0) / 2 - r)
    out = (max(qx, 0.0) ** 2 + max(qy, 0.0) ** 2) ** 0.5
    return out + min(max(qx, qy), 0.0) - r


def _disc(rows: list[bytearray], s: int, cx: float, cy: float, r: float, color_of_row) -> None:
    """원 하나를 행 구간 채우기로 (픽셀 중심 판정)"""
    y_lo, y_hi = max(0, int(cy - r - 1)), min(s - 1, int(cy + r + 1))
    for py in range(y_lo, y_hi + 1):
        dy = py + 0.5 - cy
        if dy * dy > r * r:
            continue
        half = (r * r - dy * dy) ** 0.5
        x0 = max(0, int(cx - half - 0.5 + 1))
        x1 = min(s - 1, int(cx + half - 0.5))
        if x1 < x0:
            continue
        rows[py][x0 * 4 : (x1 + 1) * 4] = color_of_row(py) * (x1 - x0 + 1)


def render_base(s: int = BASE) -> list[bytearray]:
    """s×s RGBA(직선 알파) 행 목록"""
    tx0, ty0, tx1, ty1, tr = (v * s for v in TILE)
    dy, blur = SHADOW_DY * s, SHADOW_BLUR * s
    rows = []
    for py in range(s):
        row = bytearray(4 * s)
        y = py + 0.5
        # 그림자: 아래로 dy 옮긴 몸체 바깥 blur 안
        if ty0 + dy - blur <= y <= ty1 + dy + blur:
            for px in range(int(tx0 - blur), int(tx1 + blur) + 1):
                d = _rrect_dist(px + 0.5, y - dy, tx0, ty0, tx1, ty1, tr)
                if d < blur:
                    k = 1.0 if d <= 0 else (1 - d / blur) ** 2
                    row[px * 4 + 3] = round(255 * SHADOW_ALPHA * k)
        # 몸체: 행 구간
        if ty0 <= y <= ty1:
            cy = min(max(y, ty0 + tr), ty1 - tr)
            half = (tr * tr - (y - cy) ** 2) ** 0.5 if abs(y - cy) <= tr else -1
            if half >= 0:
                x0 = max(0, int(tx0 + tr - half - 0.5 + 1))
                x1 = min(s - 1, int(tx1 - tr + half - 0.5))
                c = _lerp(TILE_TOP, TILE_BOTTOM, (y - ty0) / (ty1 - ty0))
                row[x0 * 4 : (x1 + 1) * 4] = bytes((*c, 255)) * (x1 - x0 + 1)
        rows.append(row)
    g0, g1 = (_T - STROKE_W) * s, (_B + STROKE_W) * s
    stroke = [bytes((*_lerp(STROKE_TOP, STROKE_BOTTOM, min(max((py + 0.5 - g0) / (g1 - g0), 0), 1)), 255)) for py in range(s)]
    r = STROKE_W / 2 * s
    for x, y in _path_points(STROKE_W / 12):
        _disc(rows, s, x * s, y * s, r, stroke.__getitem__)
    t0, t1 = TILE[1] * s, TILE[3] * s
    tile = [bytes((*_lerp(TILE_TOP, TILE_BOTTOM, min(max((py + 0.5 - t0) / (t1 - t0), 0), 1)), 255)) for py in range(s)]
    _disc(rows, s, DOT_C[0] * s, DOT_C[1] * s, (DOT_R + DOT_GAP) * s, tile.__getitem__)
    dot = bytes((*DOT, 255))
    _disc(rows, s, DOT_C[0] * s, DOT_C[1] * s, DOT_R * s, lambda _: dot)
    return rows


def downsample(src: list[bytearray], size: int, base: int = BASE) -> bytes:
    """박스 평균(프리멀티플라이 알파) → RGBA 바이트"""
    f = base // size
    assert f * size == base, size
    n = f * f
    out = bytearray()
    for oy in range(size):
        block = src[oy * f : oy * f + f]
        for ox in range(size):
            r = g = b = a = 0
            for row in block:
                for i in range(ox * f * 4, (ox * f + f) * 4, 4):
                    pa = row[i + 3]
                    if pa:
                        r += row[i] * pa
                        g += row[i + 1] * pa
                        b += row[i + 2] * pa
                        a += pa
            if a == 0:
                out += b"\0\0\0\0"
            else:
                out += bytes((round(r / a), round(g / a), round(b / a), round(a / n)))
    return bytes(out)


def png(size: int, rgba: bytes) -> bytes:
    def chunk(kind: bytes, data: bytes) -> bytes:
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF)

    raw = b"".join(b"\0" + rgba[y * size * 4 : (y + 1) * size * 4] for y in range(size))
    ihdr = struct.pack(">IIBBBBB", size, size, 8, 6, 0, 0, 0)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b"")


def icns(pngs: dict[int, bytes]) -> bytes:
    body = b""
    for kind, size in ICNS_TYPES:
        blob = pngs[size]
        body += kind + struct.pack(">I", 8 + len(blob)) + blob
    return b"icns" + struct.pack(">I", 8 + len(body)) + body


def ico(images: list[tuple[int, bytes]]) -> bytes:
    header = struct.pack("<HHH", 0, 1, len(images))
    entries = b""
    data = b""
    offset = 6 + 16 * len(images)
    for size, blob in images:
        dim = 0 if size >= 256 else size
        entries += struct.pack("<BBBBHHII", dim, dim, 0, 0, 1, 32, len(blob), offset + len(data))
        data += blob
    return header + entries + data


def main(argv: list[str]) -> int:
    if len(argv) < 2:
        print(__doc__.strip(), file=sys.stderr)
        return 2
    out = Path(argv[1])
    png_dir = Path(argv[argv.index("--png") + 1]) if "--png" in argv else None
    icns_out = Path(argv[argv.index("--icns") + 1]) if "--icns" in argv else None
    base = render_base()
    pngs: dict[int, bytes] = {}
    for size in SIZES:
        pngs[size] = png(size, downsample(base, size))
        if png_dir is not None:
            png_dir.mkdir(parents=True, exist_ok=True)
            (png_dir / f"onpdf-{size}.png").write_bytes(pngs[size])
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_bytes(ico([(size, pngs[size]) for size in ICO_SIZES]))
    print(f"{out}: {len(ICO_SIZES)} images, {out.stat().st_size} bytes")
    if icns_out is not None:
        icns_out.parent.mkdir(parents=True, exist_ok=True)
        icns_out.write_bytes(icns(pngs))
        print(f"{icns_out}: {len(ICNS_TYPES)} entries, {icns_out.stat().st_size} bytes")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
