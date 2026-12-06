# Spike #252 B: 아래 내용 내리기 — 제자리 수술(Td 보정 + q cm Q 감싸기)이 원본을 Δ 옮긴 그림과 같은가
import sys, zlib
sys.path.insert(0, str(__import__("pathlib").Path(__file__).resolve().parents[3] / "testdata" / "gen"))
from pdfgen import PdfWriter, page, pages_tree, catalog

D = 40.0  # 아래로 내릴 pt (쪽 사용자 좌표)

def build(moved: bool) -> bytes:
    def td(dt):  # BT 안 표시 연산자 감싸기
        return (f"0 {-dt:g} Td ", f" 0 {dt:g} Td") if moved else ("", "")
    a1, b1 = td(D / 0.5)  # 첫 BT: CTM 배율 0.5
    a2, b2 = td(D)
    wrap = (lambda m, s: f"q {m} cm {s} Q") if moved else (lambda m, s: s)
    ops = [
        "q 0.5 0 0 0.5 36 0 cm",
        "BT /F1 24 Tf 30 TL 1.2 Tc 72 1400 Td (Above line one) Tj 0 -30 Td (Above line two) Tj",
        f"0 -400 Td {a1}(Below line A) Tj{b1} 0 -30 Td {a1}[(Below) -500 (line B)] TJ{b1} {a1}(quote op) '{b1} ET",
        "Q",
        f"BT /F1 12 Tf 72 420 Td 3 Tw {a2}(Second block word spacing) Tj{b2} ET",
        "0.8 0.2 0.2 rg " + wrap("1 0 0 1 0 -40", "72 300 200 20 re f") + " 0 g",
        "q 100 0 0 50 72 200 cm " + wrap("1 0 0 1 0 -0.8", "/Im1 Do") + " Q",
        "BT /F1 12 Tf 72 600 Td (Stays above) Tj ET",
    ]
    data = "\n".join(ops).encode()
    w = PdfWriter(compress=False)
    font = w.add("<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>")
    pix = bytes((x * 16) % 256 for y in range(8) for x in range(16))
    im = w.stream("/Type /XObject /Subtype /Image /Width 16 /Height 8 /ColorSpace /DeviceGray /BitsPerComponent 8", pix)
    contents = w.stream("", data)
    pages = w.reserve()
    pg = page(w, pages, (612, 792), contents, f"<< /Font << /F1 {font} 0 R >> /XObject << /Im1 {im} 0 R >> >>".encode())
    pages_tree(w, pages, [pg])
    cat = catalog(w, pages)
    return w.write(root=cat, file_id=b"0123456789abcdef")

for name, moved in (("orig", False), ("moved", True)):
    open(f"{name}.pdf", "wb").write(build(moved))
