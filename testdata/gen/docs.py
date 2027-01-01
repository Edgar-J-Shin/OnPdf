"""테스트 문서 생성 함수들. 각 함수는 PDF 바이트를 돌려준다. 결정적(날짜·난수 없음)."""

from __future__ import annotations

import json
from pathlib import Path

import pdfgen as g
from pdfgen import PdfWriter, content, fmt, text_string

ROOT = Path(__file__).resolve().parents[1]
FONT_JSON = ROOT / "fonts" / "NotoSansKR-subset.json"
FONT_TTF = ROOT / "fonts" / "NotoSansKR-subset.ttf"


def _helv_resources(font: int) -> bytes:
    return b"<< /Font << /F1 %d 0 R >> >>" % font


def _label(x: float, y: float, size: int, text: str) -> str:
    return f"BT /F1 {size} Tf {fmt(x)} {fmt(y)} Td {g.lit(text).decode('latin-1')} Tj ET"


def _border(w: float, h: float, inset: float = 18) -> str:
    return f"0.5 G 1 w {fmt(inset)} {fmt(inset)} {fmt(w - 2 * inset)} {fmt(h - 2 * inset)} re S"


# ----------------------------------------------------------------- 1. simple


def make_simple(*, xref_stream: bool = False, encrypt: g.Encryption | None = None,
                title: str = "OnPdf simple test", file_id_name: str = "simple.pdf") -> bytes:
    w = PdfWriter()
    pages = w.reserve()
    font = g.simple_font(w)
    c1 = w.stream(b"", content(
        "BT /F1 24 Tf 72 720 Td (OnPdf M0 test page) Tj ET",
        "BT /F1 12 Tf 72 690 Td (Letter portrait, Helvetica, Apache-2.0) Tj ET",
        "0 0 1 rg 72 500 200 120 re f",
        "1 0 0 RG 4 w 320 500 m 540 620 l S",
        "0.5 g 72 100 468 40 re f",
    ), compress=False)
    p1 = g.page(w, pages, g.LETTER, c1, _helv_resources(font))
    c2 = w.stream(b"", content(
        "BT /F1 24 Tf 72 540 Td (Page 2: landscape) Tj ET",
        "0 0.6 0 rg 72 72 300 300 re f",
    ), compress=False)
    p2 = g.page(w, pages, (792, 612), c2, _helv_resources(font))
    g.pages_tree(w, pages, [p1, p2])
    root = g.catalog(w, pages)
    info = w.reserve()
    if encrypt is not None:
        # 암호 문서의 문자열은 객체별 키로 암호화해야 한다
        w.encryptor = encrypt
        encrypt.prepare(g.file_id_for(file_id_name))
        w.set(info, b"<< /Title " + w.enc_text(info, title) + b" /Producer " + w.enc_text(info, "onpdf pdfgen")
              + b" /CreationDate " + w.enc_text(info, "D:20260101000000Z") + b" >>")
    else:
        g.info_dict(w, title, num=info)
    return w.write(root=root, info=info, file_id=g.file_id_for(file_id_name), xref_stream=xref_stream,
                   encrypt=encrypt)


# ----------------------------------------------------------------- 2. korean-embedded


def _load_font_meta() -> dict:
    if not FONT_JSON.exists():
        raise SystemExit(f"{FONT_JSON} 이 없습니다. python3 testdata/gen/fetch_font.py 를 먼저 실행하세요")
    return json.loads(FONT_JSON.read_text(encoding="utf-8"))


def _cid_text(meta: dict, s: str) -> tuple[str, set[int]]:
    """문자열 → Identity-H 용 GID hex 문자열. 사용한 GID 집합도 돌려준다."""
    gids = []
    for ch in s:
        if ch not in meta["glyphs"]:
            raise SystemExit(f"폰트 서브셋에 없는 글자: {ch!r} — fetch_font.py 의 TEXT 에 추가")
        gids.append(meta["glyphs"][ch]["gid"])
    return "<" + "".join("%04X" % gid for gid in gids) + ">", set(gids)


def make_korean_embedded() -> bytes:
    meta = _load_font_meta()
    lines = [
        (24, "안녕하세요, OnPdf 입니다."),
        (14, "한글 CID 폰트 임베딩 테스트 문서입니다."),
        (14, "가나다라마바사아자차카타파하 0123456789"),
        (14, "대한민국 서울특별시 - Mixed with English text."),
    ]
    used: set[int] = set()
    ops = []
    y = 720
    for size, text in lines:
        hexs, gids = _cid_text(meta, text)
        used |= gids
        ops.append(f"BT /F0 {size} Tf 72 {y} Td {hexs} Tj ET")
        y -= size * 2
    ops.append("0.2 0.4 0.8 rg 72 420 468 6 re f")

    w = PdfWriter()
    pages = w.reserve()
    ttf = FONT_TTF.read_bytes()
    font_file = w.stream(b"/Length1 %d" % len(ttf), ttf)
    gid_width = {v["gid"]: v["width"] for v in meta["glyphs"].values()}
    widths = b" ".join(b"%d [%d]" % (gid, gid_width[gid]) for gid in sorted(used))
    bbox = b" ".join(b"%d" % v for v in meta["bbox"])
    # 서브셋 폰트 이름은 6글자 태그 + '+' 접두 (PDF 32000 9.6.4)
    font_name = b"ABCDEF+" + meta["family"].encode()
    descriptor = w.add(
        b"<< /Type /FontDescriptor /FontName /%s /Flags 4 /FontBBox [%s] /ItalicAngle 0 /Ascent %d "
        b"/Descent %d /CapHeight %d /StemV 80 /FontFile2 %d 0 R >>"
        % (font_name, bbox, meta["ascent"], meta["descent"], meta["cap_height"], font_file))
    cid_font = w.add(
        b"<< /Type /Font /Subtype /CIDFontType2 /BaseFont /%s "
        b"/CIDSystemInfo << /Registry (Adobe) /Ordering (Identity) /Supplement 0 >> "
        b"/FontDescriptor %d 0 R /DW 1000 /W [%s] /CIDToGIDMap /Identity >>"
        % (font_name, descriptor, widths))
    # ToUnicode: GID(=CID) → 유니코드. 없으면 텍스트 추출·검색·복사가 GID 를 문자로 돌려준다
    gid_char = sorted((v["gid"], ch) for ch, v in meta["glyphs"].items() if v["gid"] in used)
    bfchars = "\n".join("<%04X> <%s>" % (gid, ch.encode("utf-16-be").hex().upper()) for gid, ch in gid_char)
    tounicode = w.stream(b"", (
        "/CIDInit /ProcSet findresource begin\n12 dict begin\nbegincmap\n"
        "/CIDSystemInfo << /Registry (Adobe) /Ordering (UCS) /Supplement 0 >> def\n"
        "/CMapName /Adobe-Identity-UCS def\n/CMapType 2 def\n"
        "1 begincodespacerange\n<0000> <FFFF>\nendcodespacerange\n"
        f"{len(gid_char)} beginbfchar\n{bfchars}\nendbfchar\n"
        "endcmap\nCMapName currentdict /CMap defineresource pop\nend\nend\n").encode("latin-1"))
    type0 = w.add(b"<< /Type /Font /Subtype /Type0 /BaseFont /%s /Encoding /Identity-H /DescendantFonts [%d 0 R] "
                  b"/ToUnicode %d 0 R >>" % (font_name, cid_font, tounicode))
    c = w.stream(b"", content(*ops))
    p = g.page(w, pages, g.A4, c, b"<< /Font << /F0 %d 0 R >> >>" % type0)
    g.pages_tree(w, pages, [p])
    root = g.catalog(w, pages)
    info = g.info_dict(w, "한글 임베딩 폰트 테스트")
    return w.write(root=root, info=info, file_id=g.file_id_for("korean-embedded.pdf"))


# ----------------------------------------------------------------- 3. korean-system-font


def make_korean_system_font() -> bytes:
    w = PdfWriter()
    pages = w.reserve()
    descriptor = w.add(
        b"<< /Type /FontDescriptor /FontName /HYSMyeongJo-Medium /Flags 6 /FontBBox [-92 -250 1010 898] "
        b"/ItalicAngle 0 /Ascent 880 /Descent -120 /CapHeight 720 /StemV 80 >>")
    cid_font = w.add(
        b"<< /Type /Font /Subtype /CIDFontType0 /BaseFont /HYSMyeongJo-Medium "
        b"/CIDSystemInfo << /Registry (Adobe) /Ordering (Korea1) /Supplement 2 >> "
        b"/FontDescriptor %d 0 R /DW 1000 >>" % descriptor)
    type0 = w.add(b"<< /Type /Font /Subtype /Type0 /BaseFont /HYSMyeongJo-Medium /Encoding /UniKS-UCS2-H "
                  b"/DescendantFonts [%d 0 R] >>" % cid_font)
    helv = g.simple_font(w)
    c = w.stream(b"", content(
        f"BT /F0 24 Tf 72 720 Td {g.ucs2('안녕하세요, 시스템 폰트입니다.').decode()} Tj ET",
        f"BT /F0 14 Tf 72 680 Td {g.ucs2('비임베딩 한글 CID 폰트 (Adobe-Korea1, UniKS-UCS2-H)').decode()} Tj ET",
        _label(72, 640, 12, "Non-embedded Korean font: rendering depends on system fonts."),
    ))
    p = g.page(w, pages, g.A4, c, b"<< /Font << /F0 %d 0 R /F1 %d 0 R >> >>" % (type0, helv))
    g.pages_tree(w, pages, [p])
    root = g.catalog(w, pages)
    info = g.info_dict(w, "한글 시스템 폰트 테스트")
    return w.write(root=root, info=info, file_id=g.file_id_for("korean-system-font.pdf"))


# ----------------------------------------------------------------- 4~6. 암호


def make_encrypted_rc4_user() -> bytes:
    return make_simple(encrypt=g.Encryption("user", "owner"), title="Encrypted RC4 user",
                       file_id_name="encrypted-rc4-user.pdf")


def make_encrypted_rc4_latin() -> bytes:
    # 비ASCII 열기 암호의 RC4 R3 (#264): 암호 바이트는 PDFDocEncoding(Latin-1) — UTF-8 로 입력한 "hôtel" 을
    # qpdf 가 바꿔 시도해야 열린다 (PDFium 은 바꿔 준다)
    return make_simple(encrypt=g.Encryption("hôtel", "owner"), title="Encrypted RC4 Latin password",
                       file_id_name="encrypted-rc4-latin.pdf")


def make_encrypted_owner_only() -> bytes:
    # 사용자 암호 없음, 소유자 암호만. 인쇄·수정·복사 금지 (P = -3904)
    return make_simple(encrypt=g.Encryption("", "owner", permissions=-3904), title="Encrypted owner only",
                       file_id_name="encrypted-owner-only.pdf")


# ----------------------------------------------------------------- 7. scanned


def make_scanned() -> bytes:
    w = PdfWriter()
    pages = w.reserve()
    width, height = 306, 396
    kids = []
    for page_no in range(3):
        rnd = g.lcg(1000 + page_no)
        px = bytearray(width * height)
        for y in range(height):
            # 텍스트 줄처럼 보이는 어두운 띠: 24px 간격, 위아래 여백
            in_band = 40 <= y <= height - 40 and (y % 24) < 9
            for x in range(width):
                r = next(rnd)
                base = 236 + (r % 20)  # 종이 톤 노이즈
                if in_band and 30 <= x <= width - 30 and (r % 7) < 5:
                    base = 40 + (r % 60)  # 글자 조각
                px[y * width + x] = min(255, base)
        img = w.stream(b"/Type /XObject /Subtype /Image /Width %d /Height %d /ColorSpace /DeviceGray /BitsPerComponent 8"
                       % (width, height), bytes(px))
        c = w.stream(b"", content("q 612 0 0 792 0 0 cm /Im1 Do Q"))
        kids.append(g.page(w, pages, g.LETTER, c, b"<< /XObject << /Im1 %d 0 R >> >>" % img))
    g.pages_tree(w, pages, kids)
    root = g.catalog(w, pages)
    info = g.info_dict(w, "Scanned document (image only)")
    return w.write(root=root, info=info, file_id=g.file_id_for("scanned.pdf"))


# ----------------------------------------------------------------- 8. form-acro


def make_form_acro() -> bytes:
    w = PdfWriter()
    pages = w.reserve()
    helv = g.simple_font(w)
    zadb = w.add(b"<< /Type /Font /Subtype /Type1 /BaseFont /ZapfDingbats >>")
    page_num = w.reserve()
    # AP 스트림은 /DR 을 보지 않으므로 체크 표시용 ZaDb 도 AP 리소스에 넣는다
    res_font = b"<< /Font << /Helv %d 0 R /ZaDb %d 0 R >> >>" % (helv, zadb)

    def ap(width: float, height: float, *ops: str) -> int:
        return w.stream(b"/Type /XObject /Subtype /Form /BBox [0 0 %s %s] /Resources %s"
                        % (fmt(width).encode(), fmt(height).encode(), res_font), content(*ops))

    fields = []
    # 텍스트 필드
    ap_tx = ap(200, 24, "0.9 0.9 1 rg 0 0 200 24 re f", "0 G 0.5 w 0.25 0.25 199.5 23.5 re S",
               "/Tx BMC BT /Helv 12 Tf 0 g 4 7 Td (Hong Gil-dong) Tj ET EMC")
    fields.append(w.add(
        b"<< /Type /Annot /Subtype /Widget /FT /Tx /T (name) /V (Hong Gil-dong) /DA (/Helv 12 Tf 0 g) "
        b"/Rect [150 680 350 704] /F 4 /P %d 0 R /AP << /N %d 0 R >> >>" % (page_num, ap_tx)))
    # 체크박스
    ap_on = ap(18, 18, "0 G 1 w 0.5 0.5 17 17 re S", "0 g BT /ZaDb 14 Tf 3 3 Td (4) Tj ET")
    ap_off = ap(18, 18, "0 G 1 w 0.5 0.5 17 17 re S")
    fields.append(w.add(
        b"<< /Type /Annot /Subtype /Widget /FT /Btn /T (agree) /V /Yes /AS /Yes /DA (/ZaDb 0 Tf 0 g) "
        b"/Rect [150 640 168 658] /F 4 /P %d 0 R /AP << /N << /Yes %d 0 R /Off %d 0 R >> >> >>"
        % (page_num, ap_on, ap_off)))
    # 라디오 (부모 필드 + 위젯 2개)
    radio = w.reserve()
    ap_ron = ap(16, 16, "0 G 1 w 8 1 m 11.9 1 15 4.1 15 8 c 15 11.9 11.9 15 8 15 c 4.1 15 1 11.9 1 8 c 1 4.1 4.1 1 8 1 c s",
                "0 g 8 4 m 10.2 4 12 5.8 12 8 c 12 10.2 10.2 12 8 12 c 5.8 12 4 10.2 4 8 c 4 5.8 5.8 4 8 4 c f")
    ap_roff = ap(16, 16, "0 G 1 w 8 1 m 11.9 1 15 4.1 15 8 c 15 11.9 11.9 15 8 15 c 4.1 15 1 11.9 1 8 c 1 4.1 4.1 1 8 1 c s")
    r1 = w.add(b"<< /Type /Annot /Subtype /Widget /Parent %d 0 R /AS /A /Rect [150 600 166 616] /F 4 /P %d 0 R "
               b"/AP << /N << /A %d 0 R /Off %d 0 R >> >> >>" % (radio, page_num, ap_ron, ap_roff))
    r2 = w.add(b"<< /Type /Annot /Subtype /Widget /Parent %d 0 R /AS /Off /Rect [250 600 266 616] /F 4 /P %d 0 R "
               b"/AP << /N << /B %d 0 R /Off %d 0 R >> >> >>" % (radio, page_num, ap_ron, ap_roff))
    w.set(radio, b"<< /FT /Btn /Ff 49152 /T (choice) /V /A /Kids [%d 0 R %d 0 R] /DA (/ZaDb 0 Tf 0 g) >>" % (r1, r2))
    fields.append(radio)
    # 콤보
    ap_ch = ap(160, 24, "1 g 0 0 160 24 re f", "0 G 0.5 w 0.25 0.25 159.5 23.5 re S",
               "BT /Helv 12 Tf 0 g 4 7 Td (Seoul) Tj ET")
    fields.append(w.add(
        b"<< /Type /Annot /Subtype /Widget /FT /Ch /Ff 131072 /T (city) /V (Seoul) /Opt [(Seoul) (Busan) (Daegu)] "
        b"/DA (/Helv 12 Tf 0 g) /Rect [150 550 310 574] /F 4 /P %d 0 R /AP << /N %d 0 R >> >>" % (page_num, ap_ch)))

    c = w.stream(b"", content(
        _label(72, 740, 18, "AcroForm test"),
        _label(72, 686, 12, "Name:"), _label(72, 645, 12, "Agree:"),
        _label(72, 604, 12, "Choice:"), _label(176, 604, 12, "A"), _label(276, 604, 12, "B"),
        _label(72, 557, 12, "City:"),
    ))
    annots = [fields[0], fields[1], r1, r2, fields[3]]
    g.page(w, pages, g.LETTER, c, b"<< /Font << /F1 %d 0 R >> >>" % helv, annots=annots, num=page_num)
    g.pages_tree(w, pages, [page_num])
    acro = (b" /AcroForm << /Fields [" + b" ".join(b"%d 0 R" % f for f in fields)
            + b"] /DR << /Font << /Helv %d 0 R /ZaDb %d 0 R >> >> /DA (/Helv 0 Tf 0 g) /NeedAppearances false >>"
            % (helv, zadb))
    root = g.catalog(w, pages, acro)
    info = g.info_dict(w, "AcroForm fields")
    return w.write(root=root, info=info, file_id=g.file_id_for("form-acro.pdf"))


# ----------------------------------------------------------------- 8b. form-fields (#51)


def make_form_fields() -> bytes:
    """폼 채우기 테스트: 한 줄·여러 줄·읽기 전용·MaxLen 텍스트, 체크박스, 기본 선택 없는 라디오, 편집 가능 콤보,
    다중 선택 목록. 2쪽(/Rotate 90)에 이름 필드의 둘째 위젯과 서명 필드."""
    w = PdfWriter()
    pages = w.reserve()
    helv = g.simple_font(w)
    zadb = w.add(b"<< /Type /Font /Subtype /Type1 /BaseFont /ZapfDingbats >>")
    p1, p2 = w.reserve(), w.reserve()
    res_font = b"<< /Font << /Helv %d 0 R /ZaDb %d 0 R >> >>" % (helv, zadb)
    mk = b"/MK << /BG [0.95 0.95 1] /BC [0 0 0] >>"

    def ap(width: float, height: float, *ops: str) -> int:
        return w.stream(b"/Type /XObject /Subtype /Form /BBox [0 0 %s %s] /Resources %s"
                        % (fmt(width).encode(), fmt(height).encode(), res_font), content(*ops))

    def text_ap(width: float, height: float, value: str = "") -> int:
        ops = ["0.95 0.95 1 rg 0 0 %s %s re f" % (fmt(width), fmt(height)),
               "0 G 0.5 w 0.25 0.25 %s %s re S" % (fmt(width - 0.5), fmt(height - 0.5))]
        if value:
            ops.append("/Tx BMC BT /Helv 12 Tf 0 g 3 %s Td %s Tj ET EMC" % (fmt(height / 2 - 4), g.lit(value).decode("latin-1")))
        return ap(width, height, *ops)

    def rect(x0: float, y0: float, x1: float, y1: float) -> bytes:
        return b"/Rect [%s %s %s %s]" % tuple(fmt(v).encode() for v in (x0, y0, x1, y1))

    fields: list[int] = []
    p1_annots: list[int] = []
    p2_annots: list[int] = []
    # 이름: 부모 필드 + 위젯 2개 (1쪽, 2쪽) — 같은 값을 공유한다
    name = w.reserve()
    n1 = w.add(b"<< /Type /Annot /Subtype /Widget /Parent %d 0 R %s /F 4 /P %d 0 R %s /AP << /N %d 0 R >> >>"
               % (name, rect(150, 690, 350, 714), p1, mk, text_ap(200, 24, "Hong")))
    n2 = w.add(b"<< /Type /Annot /Subtype /Widget /Parent %d 0 R %s /F 4 /P %d 0 R %s /AP << /N %d 0 R >> >>"
               % (name, rect(100, 500, 300, 524), p2, mk, text_ap(200, 24, "Hong")))
    w.set(name, b"<< /FT /Tx /T (name) /V (Hong) /DA (/Helv 12 Tf 0 g) /Kids [%d 0 R %d 0 R] >>" % (n1, n2))
    fields.append(name)
    p1_annots.append(n1)
    p2_annots.append(n2)

    def text_field(title: str, r: tuple[float, float, float, float], extra: bytes = b"", value: str = "") -> int:
        v = b" /V " + g.lit(value) if value else b""
        num = w.add(b"<< /Type /Annot /Subtype /Widget /FT /Tx /T %s%s /DA (/Helv 12 Tf 0 g) %s /F 4 /P %d 0 R %s%s "
                    b"/AP << /N %d 0 R >> >>"
                    % (g.lit(title), v, rect(*r), p1, mk, extra, text_ap(r[2] - r[0], r[3] - r[1], value)))
        fields.append(num)
        p1_annots.append(num)
        return num

    text_field("address", (150, 610, 450, 670), b" /Ff 4096")
    text_field("empid", (150, 570, 300, 594), b" /Ff 1", "A-1024")
    text_field("zip", (150, 530, 230, 554), b" /MaxLen 5")
    # 동의 (체크박스, 꺼짐)
    on = ap(18, 18, "0 G 1 w 0.5 0.5 17 17 re S", "0 g BT /ZaDb 14 Tf 3 3 Td (4) Tj ET")
    off = ap(18, 18, "0 G 1 w 0.5 0.5 17 17 re S")
    agree = w.add(b"<< /Type /Annot /Subtype /Widget /FT /Btn /T (agree) /V /Off /AS /Off /DA (/ZaDb 0 Tf 0 g) %s /F 4 "
                  b"/P %d 0 R /MK << /CA (4) >> /AP << /N << /Yes %d 0 R /Off %d 0 R >> >> >>"
                  % (rect(150, 490, 168, 508), p1, on, off))
    fields.append(agree)
    p1_annots.append(agree)
    # 성별 (라디오 3개, 기본 선택 없음, NoToggleToOff)
    ring = "0 G 1 w 8 1 m 11.9 1 15 4.1 15 8 c 15 11.9 11.9 15 8 15 c 4.1 15 1 11.9 1 8 c 1 4.1 4.1 1 8 1 c s"
    dot = "0 g 8 4 m 10.2 4 12 5.8 12 8 c 12 10.2 10.2 12 8 12 c 5.8 12 4 10.2 4 8 c 4 5.8 5.8 4 8 4 c f"
    r_on, r_off = ap(16, 16, ring, dot), ap(16, 16, ring)
    gender = w.reserve()
    kids = []
    for i, state in enumerate(("M", "F", "X")):
        x = 150 + i * 80
        k = w.add(b"<< /Type /Annot /Subtype /Widget /Parent %d 0 R /AS /Off %s /F 4 /P %d 0 R /MK << /CA (l) >> "
                  b"/AP << /N << /%s %d 0 R /Off %d 0 R >> >> >>"
                  % (gender, rect(x, 450, x + 16, 466), p1, state.encode(), r_on, r_off))
        kids.append(k)
        p1_annots.append(k)
    w.set(gender, b"<< /FT /Btn /Ff 49152 /T (gender) /DA (/ZaDb 0 Tf 0 g) /Kids [%s] >>"
          % b" ".join(b"%d 0 R" % k for k in kids))
    fields.append(gender)
    # 도시 (편집 가능 콤보)
    city = w.add(b"<< /Type /Annot /Subtype /Widget /FT /Ch /Ff 393216 /T (city) /V (Seoul) "
                 b"/Opt [(Seoul) (Busan) (Daegu)] /DA (/Helv 12 Tf 0 g) %s /F 4 /P %d 0 R %s /AP << /N %d 0 R >> >>"
                 % (rect(150, 400, 310, 424), p1, mk, text_ap(160, 24, "Seoul")))
    fields.append(city)
    p1_annots.append(city)
    # 과목 (다중 선택 목록, 선택 없음)
    subjects = w.add(b"<< /Type /Annot /Subtype /Widget /FT /Ch /Ff 2097152 /T (subjects) "
                     b"/Opt [(Math) (Science) (Art) (Music)] /DA (/Helv 12 Tf 0 g) %s /F 4 /P %d 0 R %s "
                     b"/AP << /N %d 0 R >> >>" % (rect(150, 300, 310, 380), p1, mk, text_ap(160, 80)))
    fields.append(subjects)
    p1_annots.append(subjects)
    # 2쪽 서명 칸 (채우지 않는다)
    sig = w.add(b"<< /Type /Annot /Subtype /Widget /FT /Sig /T (signature) %s /F 4 /P %d 0 R >>"
                % (rect(100, 400, 300, 450), p2))
    fields.append(sig)
    p2_annots.append(sig)

    c1 = w.stream(b"", content(
        _label(72, 740, 18, "Form fields test"),
        _label(72, 696, 12, "Name:"), _label(72, 650, 12, "Address:"), _label(72, 576, 12, "Employee:"),
        _label(72, 536, 12, "Zip:"), _label(72, 494, 12, "Agree:"), _label(72, 454, 12, "Gender:"),
        _label(170, 454, 12, "M"), _label(250, 454, 12, "F"), _label(330, 454, 12, "X"),
        _label(72, 406, 12, "City:"), _label(72, 366, 12, "Subjects:"),
    ))
    g.page(w, pages, g.LETTER, c1, b"<< /Font << /F1 %d 0 R >> >>" % helv, annots=p1_annots, num=p1)
    c2 = w.stream(b"", content(_label(72, 740, 18, "Page 2 (rotated)"), _label(30, 506, 12, "Name:"),
                               _label(30, 420, 12, "Sign:")))
    g.page(w, pages, g.LETTER, c2, b"<< /Font << /F1 %d 0 R >> >>" % helv, rotate=90, annots=p2_annots, num=p2)
    g.pages_tree(w, pages, [p1, p2])
    acro = (b" /AcroForm << /Fields [" + b" ".join(b"%d 0 R" % f for f in fields)
            + b"] /DR << /Font << /Helv %d 0 R /ZaDb %d 0 R >> >> /DA (/Helv 0 Tf 0 g) /NeedAppearances false >>"
            % (helv, zadb))
    root = g.catalog(w, pages, acro)
    info = g.info_dict(w, "Form fields")
    return w.write(root=root, info=info, file_id=g.file_id_for("form-fields.pdf"))


# ----------------------------------------------------------------- 8b2. form-shared (#169)


def make_form_shared() -> bytes:
    """같은 이름 위젯 공유(#169): 텍스트(title)·체크박스(ok)·콤보(color)·목록(tags) 필드가 각각 1쪽·2쪽에 위젯을
    하나씩 둔다(부모 필드 + /Kids). 3쪽은 폼이 없다. 값을 바꾸면 두 쪽 위젯의 모양이 함께 바뀌어야 한다."""
    w = PdfWriter()
    pages = w.reserve()
    helv = g.simple_font(w)
    zadb = w.add(b"<< /Type /Font /Subtype /Type1 /BaseFont /ZapfDingbats >>")
    page_nums = [w.reserve(), w.reserve(), w.reserve()]
    res_font = b"<< /Font << /Helv %d 0 R /ZaDb %d 0 R >> >>" % (helv, zadb)
    mk = b"/MK << /BG [0.95 0.95 1] /BC [0 0 0] >>"

    def ap(width: float, height: float, *ops: str) -> int:
        return w.stream(b"/Type /XObject /Subtype /Form /BBox [0 0 %s %s] /Resources %s"
                        % (fmt(width).encode(), fmt(height).encode(), res_font), content(*ops))

    def text_ap(width: float, height: float, value: str = "") -> int:
        ops = ["0.95 0.95 1 rg 0 0 %s %s re f" % (fmt(width), fmt(height)),
               "0 G 0.5 w 0.25 0.25 %s %s re S" % (fmt(width - 0.5), fmt(height - 0.5))]
        if value:
            ops.append("/Tx BMC BT /Helv 12 Tf 0 g 3 %s Td %s Tj ET EMC"
                       % (fmt(height - 16), g.lit(value).decode("latin-1")))
        return ap(width, height, *ops)

    def rect(x0: float, y0: float, x1: float, y1: float) -> bytes:
        return b"/Rect [%s %s %s %s]" % tuple(fmt(v).encode() for v in (x0, y0, x1, y1))

    annots: list[list[int]] = [[], [], []]
    on = ap(18, 18, "0 G 1 w 0.5 0.5 17 17 re S", "0 g BT /ZaDb 14 Tf 3 3 Td (4) Tj ET")
    off = ap(18, 18, "0 G 1 w 0.5 0.5 17 17 re S")

    def shared(parent_body: bytes, r: tuple[float, float, float, float], widget_extra: bytes) -> int:
        parent = w.reserve()
        kids = []
        for page in (0, 1):
            k = w.add(b"<< /Type /Annot /Subtype /Widget /Parent %d 0 R %s /F 4 /P %d 0 R %s >>"
                      % (parent, rect(*r), page_nums[page], widget_extra))
            kids.append(k)
            annots[page].append(k)
        w.set(parent, b"<< %s /Kids [%d 0 R %d 0 R] >>" % (parent_body, kids[0], kids[1]))
        return parent

    fields = [
        shared(b"/FT /Tx /T (title) /V (Draft) /DA (/Helv 12 Tf 0 g)", (150, 690, 350, 714),
               mk + b" /AP << /N %d 0 R >>" % text_ap(200, 24, "Draft")),
        shared(b"/FT /Btn /T (ok) /V /Off /DA (/ZaDb 0 Tf 0 g)", (150, 640, 168, 658),
               b"/AS /Off /MK << /CA (4) >> /AP << /N << /Yes %d 0 R /Off %d 0 R >> >>" % (on, off)),
        shared(b"/FT /Ch /Ff 131072 /T (color) /V (Red) /Opt [(Red) (Green) (Blue)] /DA (/Helv 12 Tf 0 g)",
               (150, 590, 310, 614), mk + b" /AP << /N %d 0 R >>" % text_ap(160, 24, "Red")),
        shared(b"/FT /Ch /Ff 2097152 /T (tags) /Opt [(Alpha) (Beta) (Gamma)] /DA (/Helv 12 Tf 0 g)",
               (150, 500, 310, 560), mk + b" /AP << /N %d 0 R >>" % text_ap(160, 60)),
    ]
    labels = [_label(72, 696, 12, "Title:"), _label(72, 644, 12, "OK:"), _label(72, 596, 12, "Color:"),
              _label(72, 540, 12, "Tags:")]
    for i, title in enumerate(("Shared fields (page 1)", "Shared fields (page 2)", "No form on this page")):
        body = [_label(72, 740, 18, title)] + (labels if i < 2 else [])
        c = w.stream(b"", content(*body))
        g.page(w, pages, g.LETTER, c, b"<< /Font << /F1 %d 0 R >> >>" % helv, annots=annots[i] or None,
               num=page_nums[i])
    g.pages_tree(w, pages, page_nums)
    acro = (b" /AcroForm << /Fields [" + b" ".join(b"%d 0 R" % f for f in fields)
            + b"] /DR << /Font << /Helv %d 0 R /ZaDb %d 0 R >> >> /DA (/Helv 0 Tf 0 g) /NeedAppearances false >>"
            % (helv, zadb))
    root = g.catalog(w, pages, acro)
    info = g.info_dict(w, "Shared form fields")
    return w.write(root=root, info=info, file_id=g.file_id_for("form-shared.pdf"))


# ----------------------------------------------------------------- 8c. form-appearance (#163)


def make_form_appearance() -> bytes:
    """폼 외형 임베딩(#163) 배치 테스트: 정렬(/Q 0·1·2), 자동 크기(Tf 0), 콤(MaxLen 6), 비스듬 테두리(/BS /S /B /W 2),
    회전 칸(/MK /R 90), 여러 줄 자동 크기 + 빨강, 표시 문자열이 한글인 콤보, 비밀번호 칸. 값은 비어 있다(영문 AP)."""
    w = PdfWriter()
    pages = w.reserve()
    helv = g.simple_font(w)
    p1 = w.reserve()
    res_font = b"<< /Font << /Helv %d 0 R >> >>" % helv

    def box_ap(width: float, height: float) -> int:
        ops = ["0.95 0.95 1 rg 0 0 %s %s re f" % (fmt(width), fmt(height)),
               "0 G 1 w 0.5 0.5 %s %s re S" % (fmt(width - 1), fmt(height - 1)),
               "/Tx BMC EMC"]
        return w.stream(b"/Type /XObject /Subtype /Form /BBox [0 0 %s %s] /Resources %s"
                        % (fmt(width).encode(), fmt(height).encode(), res_font), content(*ops))

    fields: list[int] = []
    rows = [  # (이름, x, y, 폭, 높이, 추가 키)
        ("left", 150, 700, 200, 24, b""),
        ("center", 150, 666, 200, 24, b" /Q 1"),
        ("right", 150, 632, 200, 24, b" /Q 2"),
        ("auto", 150, 598, 200, 24, b" /DA (/Helv 0 Tf 0 g)"),
        ("comb", 150, 564, 180, 24, b" /Ff 16777216 /MaxLen 6"),
        ("bevel", 150, 530, 200, 24, b" /BS << /W 2 /S /B >>"),
        ("memo", 150, 440, 300, 60, b" /Ff 4096 /DA (/Helv 0 Tf 1 0 0 rg)"),
        ("secret", 150, 406, 200, 24, b" /Ff 8192"),
    ]
    for title, x, y, width, height, extra in rows:
        da = b"" if b"/DA" in extra else b" /DA (/Helv 12 Tf 0 g)"
        fields.append(w.add(
            b"<< /Type /Annot /Subtype /Widget /FT /Tx /T (%s)%s%s /Rect [%s %s %s %s] /F 4 /P %d 0 R "
            b"/MK << /BG [0.95 0.95 1] /BC [0 0 0] >> /AP << /N %d 0 R >> >>"
            % (title.encode(), da, extra, *(fmt(v).encode() for v in (x, y, x + width, y + height)), p1,
               box_ap(width, height))))
    # 회전 칸: 세로로 긴 Rect, /MK /R 90 → AP 는 가로로 긴 BBox (200×24)
    fields.append(w.add(
        b"<< /Type /Annot /Subtype /Widget /FT /Tx /T (rotated) /DA (/Helv 12 Tf 0 g) /Rect [480 300 504 500] "
        b"/F 4 /P %d 0 R /MK << /R 90 /BG [0.95 0.95 1] /BC [0 0 0] >> "
        b"/AP << /N %d 0 R >> >>" % (p1, w.stream(b"/Type /XObject /Subtype /Form /BBox [0 0 200 24] "
                                                  b"/Matrix [0 1 -1 0 24 0] /Resources " + res_font,
                                                  content("0.95 0.95 1 rg 0 0 200 24 re f", "/Tx BMC EMC")))))
    # 콤보: 내보내기 값 (seoul) 의 표시 문자열이 한글 "서울특별시"
    seoul = "서울특별시".encode("utf-16-be").hex().upper().encode()
    fields.append(w.add(
        b"<< /Type /Annot /Subtype /Widget /FT /Ch /Ff 131072 /T (pick) /V (busan) "
        b"/Opt [[(seoul) <FEFF%s>] [(busan) (Busan)]] /DA (/Helv 12 Tf 0 g) /Rect [150 370 310 394] /F 4 "
        b"/P %d 0 R /MK << /BG [0.95 0.95 1] /BC [0 0 0] >> /AP << /N %d 0 R >> >>"
        % (seoul, p1, box_ap(160, 24))))

    c1 = w.stream(b"", content(
        _label(72, 740, 18, "Form appearance test"),
        _label(72, 706, 12, "Left:"), _label(72, 672, 12, "Center:"), _label(72, 638, 12, "Right:"),
        _label(72, 604, 12, "Auto:"), _label(72, 570, 12, "Comb:"), _label(72, 536, 12, "Bevel:"),
        _label(72, 486, 12, "Memo:"), _label(72, 412, 12, "Secret:"), _label(72, 376, 12, "Pick:"),
    ))
    g.page(w, pages, g.LETTER, c1, b"<< /Font << /F1 %d 0 R >> >>" % helv, annots=fields, num=p1)
    g.pages_tree(w, pages, [p1])
    acro = (b" /AcroForm << /Fields [" + b" ".join(b"%d 0 R" % f for f in fields)
            + b"] /DR << /Font << /Helv %d 0 R >> >> /DA (/Helv 0 Tf 0 g) /NeedAppearances false >>" % helv)
    root = g.catalog(w, pages, acro)
    info = g.info_dict(w, "Form appearance")
    return w.write(root=root, info=info, file_id=g.file_id_for("form-appearance.pdf"))


# ----------------------------------------------------------------- 9. bookmarks


def make_bookmarks(page_count: int = 10) -> bytes:
    w = PdfWriter()
    pages = w.reserve()
    helv = g.simple_font(w)
    kids = []
    for i in range(page_count):
        c = w.stream(b"", content(_label(72, 720, 20, f"Bookmarks test - page {i + 1} of {page_count}"),
                                  _border(*g.LETTER)))
        kids.append(g.page(w, pages, g.LETTER, c, _helv_resources(helv)))
    g.pages_tree(w, pages, kids)

    # 3단계 트리: 1장(1쪽) > 1.1절(2쪽) > 1.1.1항(3쪽) …  총 3장 × 2절 × 1항
    outlines = w.reserve()
    items: list[dict] = []  # 각 항목: num, parent, page, title, children

    def dest(page_index: int) -> bytes:
        return b"[%d 0 R /XYZ 0 792 0]" % kids[page_index]

    chapter_nums = []
    page_index = 0
    for ch in range(3):
        ch_num = w.reserve()
        sec_nums = []
        ch_page = page_index
        page_index += 1
        for sec in range(2):
            sec_num = w.reserve()
            sec_page = page_index
            page_index += 1
            sub_num = w.reserve()
            w.set(sub_num, b"<< /Title " + text_string(f"{ch + 1}.{sec + 1}.1 항 (page {min(sec_page + 1, page_count - 1) + 1})")
                  + b" /Parent %d 0 R /Dest %s >>" % (sec_num, dest(min(sec_page + 1, page_count - 1))))
            w.set(sec_num, b"<< /Title " + text_string(f"{ch + 1}.{sec + 1} 절 (page {sec_page + 1})")
                  + b" /Parent %d 0 R /First %d 0 R /Last %d 0 R /Count 1 /Dest %s >>"
                  % (ch_num, sub_num, sub_num, dest(sec_page)))
            sec_nums.append(sec_num)
        # 형제 연결
        for a, b in zip(sec_nums, sec_nums[1:]):
            w.set(a, w.objects[a - 1][:-2] + b" /Next %d 0 R >>" % b)
            w.set(b, w.objects[b - 1][:-2] + b" /Prev %d 0 R >>" % a)
        w.set(ch_num, b"<< /Title " + text_string(f"제 {ch + 1} 장 (page {ch_page + 1})")
              + b" /Parent %d 0 R /First %d 0 R /Last %d 0 R /Count 4 /Dest %s >>"  # 절 2 + 항 2
              % (outlines, sec_nums[0], sec_nums[-1], dest(ch_page)))
        chapter_nums.append(ch_num)
    for a, b in zip(chapter_nums, chapter_nums[1:]):
        w.set(a, w.objects[a - 1][:-2] + b" /Next %d 0 R >>" % b)
        w.set(b, w.objects[b - 1][:-2] + b" /Prev %d 0 R >>" % a)
    # /Count = 열린 상태로 보이는 자손 총수: 장 3 + 절 6 + 항 6 = 15
    w.set(outlines, b"<< /Type /Outlines /First %d 0 R /Last %d 0 R /Count 15 >>" % (chapter_nums[0], chapter_nums[-1]))
    root = g.catalog(w, pages, b" /Outlines %d 0 R /PageMode /UseOutlines" % outlines)
    info = g.info_dict(w, "북마크 테스트")
    return w.write(root=root, info=info, file_id=g.file_id_for("bookmarks.pdf"))


# ----------------------------------------------------------------- 10. large-1000


def make_large(page_count: int = 1000) -> bytes:
    w = PdfWriter(version="1.5")
    pages = w.reserve()
    helv = g.simple_font(w)
    kids = []
    for i in range(page_count):
        c = w.stream(b"", content(_label(72, 720, 18, f"Page {i + 1} / {page_count}"),
                                  f"0.85 g 72 {700 - (i % 50) * 12} 300 8 re f"))
        kids.append(g.page(w, pages, g.LETTER, c, _helv_resources(helv)))
    g.pages_tree(w, pages, kids)
    root = g.catalog(w, pages)
    info = g.info_dict(w, f"Large document ({page_count} pages)")
    return w.write(root=root, info=info, file_id=g.file_id_for("large-1000.pdf"), xref_stream=True)


# ----------------------------------------------------------------- 11. mixed-sizes


def make_mixed_sizes() -> bytes:
    w = PdfWriter()
    pages = w.reserve()
    helv = g.simple_font(w)
    specs = [
        ("A4 portrait", g.A4, 0), ("A4 landscape", (g.A4[1], g.A4[0]), 0), ("Letter", g.LETTER, 0),
        ("A5", g.A5, 0), ("Business card 252x144", (252, 144), 0),
        ("A4 /Rotate 90", g.A4, 90), ("Letter /Rotate 270", g.LETTER, 270),
    ]
    kids = []
    for label, size, rotate in specs:
        c = w.stream(b"", content(_label(24, size[1] - 40, 14, f"{label}: {fmt(size[0])} x {fmt(size[1])} pt"),
                                  _border(*size, inset=12), "0.9 0.3 0.1 rg 24 24 40 40 re f"))
        kids.append(g.page(w, pages, size, c, _helv_resources(helv), rotate=rotate))
    g.pages_tree(w, pages, kids)
    root = g.catalog(w, pages)
    info = g.info_dict(w, "Mixed page sizes and rotations")
    return w.write(root=root, info=info, file_id=g.file_id_for("mixed-sizes.pdf"))


# ----------------------------------------------------------------- 12. xref-stream


def make_xref_stream() -> bytes:
    return make_simple(xref_stream=True, title="xref stream test", file_id_name="xref-stream.pdf")


# ----------------------------------------------------------------- 13. incremental-update


def make_incremental_update() -> bytes:
    base = make_simple(title="Incremental update base", file_id_name="incremental-update.pdf")
    # make_simple 의 객체 배치: 1 pages, 2 font, 3 c1, 4 p1, 5 c2, 6 p2, 7 catalog, 8 info
    new_content = 9
    new_page = 10
    c = content("BT /F1 24 Tf 72 700 Td (Page 3 added by incremental update) Tj ET", "0.8 0 0.8 rg 72 400 200 200 re f")
    objects = {
        new_content: b"<< /Length %d >>\nstream\n" % len(c) + c + b"\nendstream",
        new_page: b"<< /Type /Page /Parent 1 0 R /MediaBox [0 0 612 792] /Contents %d 0 R /Resources << /Font << /F1 2 0 R >> >> >>" % new_content,
        1: b"<< /Type /Pages /Kids [4 0 R 6 0 R %d 0 R] /Count 3 >>" % new_page,
    }
    return PdfWriter.append_update(base, objects, root=7, info=8, size=11,
                                   file_id=g.file_id_for("incremental-update.pdf"))


# ----------------------------------------------------------------- 14. annotations


def make_annotations() -> bytes:
    w = PdfWriter()
    pages = w.reserve()
    helv = g.simple_font(w)
    page_num = w.reserve()
    page2_num = w.reserve()
    # 하이라이트는 Multiply 블렌드로 글자가 비치게 한다 (Acrobat 과 같은 방식)
    gs = w.add(b"<< /Type /ExtGState /BM /Multiply >>")
    hl_ap = w.stream(b"/Type /XObject /Subtype /Form /BBox [70 696 330 722] /Resources << /ExtGState << /GS0 %d 0 R >> >>" % gs,
                     content("/GS0 gs 1 1 0 rg 70 696 260 26 re f"))
    annots = [
        w.add(b"<< /Type /Annot /Subtype /Highlight /Rect [70 696 330 722] /QuadPoints [70 722 330 722 70 696 330 696] "
              b"/C [1 1 0] /CA 1 /F 4 /P %d 0 R /Contents " % page_num + text_string("하이라이트 메모")
              + b" /AP << /N %d 0 R >> >>" % hl_ap),
        w.add(b"<< /Type /Annot /Subtype /Square /Rect [72 480 300 620] /C [1 0 0] /IC [1 0.9 0.9] /CA 0.8 "
              b"/BS << /W 3 >> /F 4 /P %d 0 R /Contents (red square) >>" % page_num),
        w.add(b"<< /Type /Annot /Subtype /Text /Rect [340 580 360 600] /C [1 0.8 0] /Name /Comment /Open false "
              b"/F 28 /P %d 0 R /T " % page_num + text_string("작성자") + b" /Contents " + text_string("메모 주석입니다") + b" >>"),
        w.add(b"<< /Type /Annot /Subtype /Link /Rect [72 400 300 420] /Border [0 0 1] /C [0 0 1] "
              b"/A << /S /URI /URI (https://github.com/Edgar-J-Shin/OnPdf) >> /F 4 /P %d 0 R >>" % page_num),
        # 내부 링크: 2쪽의 (72, 700) 으로 (/XYZ 위치 포함)
        w.add(b"<< /Type /Annot /Subtype /Link /Rect [72 360 300 380] /Border [0 0 1] /C [0 0.5 0] "
              b"/Dest [%d 0 R /XYZ 72 700 0] /F 4 /P %d 0 R >>" % (page2_num, page_num)),
        # 차단되어야 하는 스킴 (보안 테스트)
        w.add(b"<< /Type /Annot /Subtype /Link /Rect [72 320 300 340] /Border [0 0 0] "
              b"/A << /S /URI /URI (javascript:alert(1)) >> /F 4 /P %d 0 R >>" % page_num),
    ]
    c = w.stream(b"", content(
        _label(72, 740, 18, "Annotations test"),
        _label(72, 702, 14, "This sentence is highlighted in yellow."),
        _label(72, 460, 11, "Square annotation above, text (note) annotation to the right."),
        "0 0 1 rg " + _label(72, 406, 12, "Link annotation: github.com/Edgar-J-Shin/OnPdf"),
        "0 0.5 0 rg " + _label(72, 366, 12, "Internal link: go to page 2"),
        "0.5 g " + _label(72, 326, 12, "Blocked link (javascript: scheme)"),
    ))
    g.page(w, pages, g.LETTER, c, _helv_resources(helv), annots=annots, num=page_num)
    c2 = w.stream(b"", content(_label(72, 700, 18, "Link target: page 2"), _label(72, 670, 12, "The internal link lands here.")))
    g.page(w, pages, g.LETTER, c2, _helv_resources(helv), num=page2_num)
    g.pages_tree(w, pages, [page_num, page2_num])
    root = g.catalog(w, pages)
    info = g.info_dict(w, "Annotations")
    return w.write(root=root, info=info, file_id=g.file_id_for("annotations.pdf"))


def make_annotation_popup() -> bytes:
    """외부 프로그램이 만든 메모처럼 Text 주석에 /Popup 이 연결된 문서. 메모를 지울 때 Popup 도 함께 지워야 한다."""
    w = PdfWriter()
    pages = w.reserve()
    helv = g.simple_font(w)
    page_num = w.reserve()
    text_num = w.reserve()
    popup_num = w.reserve()
    w.set(text_num, b"<< /Type /Annot /Subtype /Text /Rect [340 580 360 600] /C [1 0.8 0] /Name /Comment /Open true "
          b"/F 28 /P %d 0 R /Popup %d 0 R /T " % (page_num, popup_num) + text_string("작성자")
          + b" /Contents " + text_string("팝업이 있는 메모") + b" >>")
    w.set(popup_num, b"<< /Type /Annot /Subtype /Popup /Rect [370 500 560 600] /Open true /F 28 /P %d 0 R /Parent %d 0 R >>"
          % (page_num, text_num))
    c = w.stream(b"", content(_label(72, 740, 18, "Annotation with popup"),
                              _label(72, 700, 12, "The note on the right has a linked Popup annotation.")))
    g.page(w, pages, g.LETTER, c, _helv_resources(helv), annots=[text_num, popup_num], num=page_num)
    g.pages_tree(w, pages, [page_num])
    root = g.catalog(w, pages)
    info = g.info_dict(w, "Annotation popup")
    return w.write(root=root, info=info, file_id=g.file_id_for("annotation-popup.pdf"))


def make_annotation_replies() -> bytes:
    """다른 프로그램이 만든 답글·검토 상태 (#389). 하이라이트(NM hl) ← 답글 r1 ← 답글 r2, NM 없는 메모 ←
    답글 r3(Popup 딸림) + 검토 상태 Review/Accepted + Marked/Marked. 답글은 Acrobat 처럼 부모 /Rect 에 빈
    AP(아이콘 없음)·/RT /R·/CreationDate, 한글 작성자·내용."""
    w = PdfWriter()
    pages = w.reserve()
    helv = g.simple_font(w)
    page_num = w.reserve()
    hl_num, r1_num, r2_num = w.reserve(), w.reserve(), w.reserve()
    note_num, r3_num, popup_num, state_num, marked_num = (w.reserve() for _ in range(5))
    empty_ap = w.stream(b"/Type /XObject /Subtype /Form /BBox [0 0 0 0]", b"")
    gs = w.add(b"<< /Type /ExtGState /BM /Multiply >>")
    hl_ap = w.stream(b"/Type /XObject /Subtype /Form /BBox [70 696 330 722] /Resources << /ExtGState << /GS0 %d 0 R >> >>" % gs,
                     content("/GS0 gs 1 1 0 rg 70 696 260 26 re f"))

    def reply(num: int, parent: int, rect: bytes, author: str, text: str, date: str, extra: bytes = b"") -> None:
        w.set(num, b"<< /Type /Annot /Subtype /Text /Rect " + rect + b" /F 28 /P %d 0 R /IRT %d 0 R /RT /R " % (page_num, parent)
              + b"/NM (" + num_nm(num) + b") /T " + text_string(author) + b" /Contents " + text_string(text)
              + b" /M (D:" + date.encode() + b") /CreationDate (D:" + date.encode() + b") /AP << /N %d 0 R >> " % empty_ap
              + extra + b">>")

    def num_nm(num: int) -> bytes:
        return {r1_num: b"r1", r2_num: b"r2", r3_num: b"r3", state_num: b"st", marked_num: b"mk"}[num]

    w.set(hl_num, b"<< /Type /Annot /Subtype /Highlight /Rect [70 696 330 722] /QuadPoints [70 722 330 722 70 696 330 696] "
          b"/C [1 1 0] /CA 1 /F 4 /P %d 0 R /NM (hl) /T " % page_num + text_string("검토자")
          + b" /Contents " + text_string("이 문장을 확인해 주세요") + b" /M (D:20260101090000Z) /CreationDate (D:20260101090000Z) /AP << /N %d 0 R >> >>" % hl_ap)
    reply(r1_num, hl_num, b"[70 696 330 722]", "작성자", "확인했습니다. 다음 판에 고칩니다.", "20260102100000Z")
    reply(r2_num, r1_num, b"[70 696 330 722]", "검토자", "고맙습니다.", "20260102110000Z")
    # NM 없는 메모 (답글이 달리면 엔진이 NM 을 붙인다) + Popup 이 딸린 답글 + 검토 상태 둘
    w.set(note_num, b"<< /Type /Annot /Subtype /Text /Rect [340 580 360 600] /C [1 0.8 0] /Name /Comment /Open false "
          b"/F 28 /P %d 0 R /T " % page_num + text_string("작성자") + b" /Contents " + text_string("메모 주석입니다")
          + b" /M (D:20260101120000Z) >>")
    reply(r3_num, note_num, b"[340 580 360 600]", "검토자", "메모 답글", "20260103090000Z", b"/Popup %d 0 R " % popup_num)
    w.set(popup_num, b"<< /Type /Annot /Subtype /Popup /Rect [370 500 560 600] /Open false /F 28 /P %d 0 R /Parent %d 0 R >>"
          % (page_num, r3_num))
    reply(state_num, note_num, b"[340 580 360 600]", "검토자", "Accepted set by 검토자", "20260103100000Z",
          b"/State (Accepted) /StateModel (Review) ")
    reply(marked_num, note_num, b"[340 580 360 600]", "검토자", "Marked set by 검토자", "20260103100100Z",
          b"/State (Marked) /StateModel (Marked) ")
    c = w.stream(b"", content(
        _label(72, 740, 18, "Annotation replies test"),
        _label(72, 702, 14, "This sentence is highlighted and has two replies."),
        _label(72, 560, 11, "The note on the right has a reply, an Accepted review state and a Marked state."),
    ))
    g.page(w, pages, g.LETTER, c, _helv_resources(helv),
           annots=[hl_num, r1_num, r2_num, note_num, r3_num, popup_num, state_num, marked_num], num=page_num)
    g.pages_tree(w, pages, [page_num])
    root = g.catalog(w, pages)
    info = g.info_dict(w, "Annotation replies")
    return w.write(root=root, info=info, file_id=g.file_id_for("annotation-replies.pdf"))


def make_annotation_reply_icons() -> bytes:
    """Adobe Reader 가 단 답글 (#417): 답글마다 부모 왼쪽 위에 24×24 아이콘 AP(보라)·/F 28·/Popup, /RT 는
    없다(Reader 실측). 검토 상태도 같은 아이콘. Acrobat 은 /IRT 주석을 쪽에 그리지 않지만 PDFium·PDFKit 은
    그린다 → 뷰어는 답글(Text ∧ /IRT ∧ /RT ≠ Group)을 숨긴다. 그대로 보여야 하는 것: 최상위 메모(주황),
    /RT /Group 멤버(주황)."""
    w = PdfWriter()
    pages = w.reserve()
    helv = g.simple_font(w)
    page_num = w.reserve()
    hl_num, reply_num, popup_num, state_num, note_num, group_num = (w.reserve() for _ in range(6))
    gs = w.add(b"<< /Type /ExtGState /BM /Multiply >>")
    hl_ap = w.stream(b"/Type /XObject /Subtype /Form /BBox [70 696 330 722] /Resources << /ExtGState << /GS0 %d 0 R >> >>" % gs,
                     content("/GS0 gs 1 1 0 rg 70 696 260 26 re f"))
    # Reader 의 답글 아이콘(말풍선)을 단색 사각형으로 — 픽셀 세기 쉽게
    purple_ap = w.stream(b"/Type /XObject /Subtype /Form /BBox [0 0 24 24]", content("0.6 0.28 0.89 rg 2 2 20 20 re f"))
    orange_ap = w.stream(b"/Type /XObject /Subtype /Form /BBox [0 0 24 24]", content("1 0.5 0 rg 2 2 20 20 re f"))

    def text_annot(num: int, rect: bytes, nm: bytes, author: str, text: str, date: str, ap: int, extra: bytes = b"") -> None:
        w.set(num, b"<< /Type /Annot /Subtype /Text /Rect " + rect + b" /F 28 /P %d 0 R /NM (" % page_num + nm
              + b") /T " + text_string(author) + b" /Contents " + text_string(text)
              + b" /M (D:" + date.encode() + b") /CreationDate (D:" + date.encode() + b") /AP << /N %d 0 R >> " % ap
              + extra + b">>")

    w.set(hl_num, b"<< /Type /Annot /Subtype /Highlight /Rect [70 696 330 722] /QuadPoints [70 722 330 722 70 696 330 696] "
          b"/C [1 1 0] /CA 1 /F 4 /P %d 0 R /NM (hl) /T " % page_num + text_string("검토자")
          + b" /Contents " + text_string("이 문장을 확인해 주세요") + b" /M (D:20260101090000Z) /CreationDate (D:20260101090000Z) /AP << /N %d 0 R >> >>" % hl_ap)
    # Reader 답글: /RT 없음, 부모 왼쪽 위 24×24, /C 보라, Popup 딸림
    text_annot(reply_num, b"[70 698 94 722]", b"reader-reply", "edgar", "댓글 추가", "20260226120000Z", purple_ap,
               b"/IRT %d 0 R /C [0.6 0.28 0.89] /Popup %d 0 R " % (hl_num, popup_num))
    w.set(popup_num, b"<< /Type /Annot /Subtype /Popup /Rect [370 500 560 600] /Open false /F 28 /P %d 0 R /Parent %d 0 R >>"
          % (page_num, reply_num))
    # 검토 상태(Review/Completed) — Acrobat 은 /RT /R 을 쓴다
    text_annot(state_num, b"[70 698 94 722]", b"reader-state", "edgar", "Completed set by edgar", "20260226120100Z", purple_ap,
               b"/IRT %d 0 R /RT /R /State (Completed) /StateModel (Review) /C [0.6 0.28 0.89] " % hl_num)
    # 최상위 메모(주황) 와 그 묶음(/RT /Group) 멤버(주황) — 숨기면 안 된다
    text_annot(note_num, b"[340 580 364 604]", b"note", "작성자", "메모 주석입니다", "20260101120000Z", orange_ap,
               b"/C [1 0.5 0] /Name /Comment /Open false ")
    text_annot(group_num, b"[400 580 424 604]", b"group-member", "작성자", "묶음 멤버", "20260101120100Z", orange_ap,
               b"/IRT %d 0 R /RT /Group /C [1 0.5 0] " % note_num)
    c = w.stream(b"", content(
        _label(72, 740, 18, "Annotation reply icons test"),
        _label(72, 702, 14, "This sentence is highlighted; Reader added a reply."),
        _label(72, 560, 11, "The orange note and its group member must stay visible."),
    ))
    g.page(w, pages, g.LETTER, c, _helv_resources(helv),
           annots=[hl_num, reply_num, popup_num, state_num, note_num, group_num], num=page_num)
    g.pages_tree(w, pages, [page_num])
    root = g.catalog(w, pages)
    info = g.info_dict(w, "Annotation reply icons")
    return w.write(root=root, info=info, file_id=g.file_id_for("annotation-reply-icons.pdf"))


# ----------------------------------------------------------------- 18~20


def make_empty_page() -> bytes:
    w = PdfWriter()
    pages = w.reserve()
    p = g.page(w, pages, g.LETTER, None)
    g.pages_tree(w, pages, [p])
    root = g.catalog(w, pages)
    info = g.info_dict(w, "Empty page")
    return w.write(root=root, info=info, file_id=g.file_id_for("empty-page.pdf"))


def make_unicode_metadata() -> bytes:
    w = PdfWriter()
    pages = w.reserve()
    helv = g.simple_font(w)
    c = w.stream(b"", content(_label(72, 720, 16, "Unicode metadata test (see document properties)")))
    p = g.page(w, pages, g.LETTER, c, _helv_resources(helv))
    g.pages_tree(w, pages, [p])
    root = g.catalog(w, pages)
    info = w.add(b"<< /Title " + text_string("한글 제목 — Unicode 메타데이터") + b" /Author " + text_string("홍길동")
                 + b" /Subject " + text_string("주제: 유니코드") + b" /Keywords " + text_string("한글, PDF, 테스트")
                 + b" /Producer (onpdf pdfgen) /CreationDate (D:20260101000000Z) >>")
    return w.write(root=root, info=info, file_id=g.file_id_for("unicode-metadata.pdf"))


def make_text_layout() -> bytes:
    """줄 묶음 휴리스틱 회귀용: 회전 텍스트 매트릭스, `1 Tf` + Tm 스케일, 위첨자, 2단 배치."""
    w = PdfWriter()
    pages = w.reserve()
    helv = g.simple_font(w)
    c = w.stream(b"", content(
        "BT /F1 12 Tf 1 0 0 1 72 700 Tm (Normal line of text) Tj ET",
        # 90도 회전 텍스트 매트릭스: 글이 위로 흐른다 (세로 축 라벨)
        "BT /F1 12 Tf 0 1 -1 0 520 300 Tm (Rotated text matrix) Tj ET",
        # Cairo/Skia 식: 1 Tf + Tm 스케일 12, 위첨자는 8 스케일로 4pt 올림
        "BT /F1 1 Tf 12 0 0 12 72 600 Tm (E=mc) Tj ET",
        "BT /F1 1 Tf 8 0 0 8 103 604 Tm (2) Tj ET",
        # 같은 기준선의 두 단 (x 가 크게 뒤로 감 → 새 줄이 아니라 같은 줄로 취급되면 안 됨: 두 번째 Tj 가 앞 x 로 돌아감)
        "BT /F1 12 Tf 1 0 0 1 300 500 Tm (Right column) Tj ET",
        "BT /F1 12 Tf 1 0 0 1 72 500 Tm (Left column) Tj ET",
    ))
    p = g.page(w, pages, g.LETTER, c, _helv_resources(helv))
    g.pages_tree(w, pages, [p])
    root = g.catalog(w, pages)
    info = g.info_dict(w, "Text layout heuristics")
    return w.write(root=root, info=info, file_id=g.file_id_for("text-layout.pdf"))


def make_print_flags() -> bytes:
    """인쇄 플래그 주석 + 문서 인쇄 기본값.
    녹색 상자: /F 0 (Print 비트 없음) → 화면에만 보이고 인쇄되지 않는다.
    빨간 상자: /F 36 (Print + NoView) → 화면에 안 보이고 인쇄에만 나온다.
    /ViewerPreferences: PrintScaling None, NumCopies 2, PrintPageRange [2 2](1 기준, 2쪽만), 긴 쪽 양면."""
    w = PdfWriter()
    pages = w.reserve()
    helv = g.simple_font(w)
    page_nums = [w.reserve(), w.reserve()]

    def box_ap(rect: tuple[int, int, int, int], rgb: str) -> int:
        x0, y0, x1, y1 = rect
        return w.stream(b"/Type /XObject /Subtype /Form /BBox [%d %d %d %d]" % rect,
                        content(f"{rgb} rg {x0} {y0} {x1 - x0} {y1 - y0} re f"))

    screen_rect = (72, 520, 272, 640)
    print_rect = (340, 520, 540, 640)
    annots = [
        w.add(b"<< /Type /Annot /Subtype /Square /Rect [%d %d %d %d] /F 0 /P %d 0 R /Contents (screen only) "
              b"/AP << /N %d 0 R >> >>" % (*screen_rect, page_nums[0], box_ap(screen_rect, "0 0.6 0"))),
        w.add(b"<< /Type /Annot /Subtype /Square /Rect [%d %d %d %d] /F 36 /P %d 0 R /Contents (print only) "
              b"/AP << /N %d 0 R >> >>" % (*print_rect, page_nums[0], box_ap(print_rect, "0.85 0 0"))),
    ]
    c1 = w.stream(b"", content(_label(72, 720, 20, "Print flags test - page 1"),
                               _label(72, 650, 12, "Left: SCREEN ONLY (green)"),
                               _label(340, 650, 12, "Right: PRINT ONLY (red)")))
    c2 = w.stream(b"", content(_label(72, 720, 20, "Print flags test - page 2 (PrintPageRange)")))
    kids = [g.page(w, pages, g.LETTER, c1, _helv_resources(helv), annots=annots, num=page_nums[0]),
            g.page(w, pages, g.LETTER, c2, _helv_resources(helv), num=page_nums[1])]
    g.pages_tree(w, pages, kids)
    root = g.catalog(w, pages, b" /ViewerPreferences << /PrintScaling /None /NumCopies 2 /PrintPageRange [2 2] "
                               b"/Duplex /DuplexFlipLongEdge >>")
    info = g.info_dict(w, "Print flags and viewer preferences")
    return w.write(root=root, info=info, file_id=g.file_id_for("print-flags.pdf"))


def make_print_low_res() -> bytes:
    # 소유자 암호만, 인쇄는 허용하되 고품질 인쇄(비트 12) 금지 → 저해상도 인쇄만 (P = -2052)
    return make_simple(encrypt=g.Encryption("", "owner", permissions=-2052), title="Print low resolution only",
                       file_id_name="print-low-res.pdf")


def make_unicode_map_error() -> bytes:
    """ToUnicode 없는 Type3 글꼴 + 표준 글리프 이름 목록(AGL) 밖 이름(/g1 /g2) → PDFium 유니코드 매핑 오류.
    글자 코드 65·66 을 그린다. PDFium 값은 "ABAB" 지만 뷰어는 매핑 오류 글자를 U+FFFD 로 추출한다 (#12 C1)."""
    w = PdfWriter()
    pages = w.reserve()
    helv = g.simple_font(w)
    g1 = w.stream(b"", content("600 0 0 0 500 700 d1", "50 0 400 700 re f"))
    g2 = w.stream(b"", content("600 0 0 0 500 700 d1", "50 0 400 350 re f"))
    t3 = w.add(b"<< /Type /Font /Subtype /Type3 /FontBBox [0 0 600 700] /FontMatrix [0.001 0 0 0.001 0 0] "
               b"/CharProcs << /g1 %d 0 R /g2 %d 0 R >> /Encoding << /Type /Encoding /Differences [65 /g1 /g2] >> "
               b"/FirstChar 65 /LastChar 66 /Widths [600 600] /Resources << >> >>" % (g1, g2))
    c = w.stream(b"", content(_label(72, 740, 14, "Unicode map error test (Type3, no ToUnicode)"),
                              "BT /T3 24 Tf 72 680 Td (ABAB) Tj ET"))
    kids = [g.page(w, pages, g.LETTER, c, b"<< /Font << /F1 %d 0 R /T3 %d 0 R >> >>" % (helv, t3))]
    g.pages_tree(w, pages, kids)
    root = g.catalog(w, pages)
    info = g.info_dict(w, "Unicode map error (Type3 without ToUnicode)")
    return w.write(root=root, info=info, file_id=g.file_id_for("unicode-map-error.pdf"))


def make_signed_dummy() -> bytes:
    """전자서명 필드 1개(가짜 서명값). 암호학적으로 유효하지 않지만 PDFium 의 서명 수(FPDF_GetSignatureCount)는 1.
    뷰어는 서명 문서를 증분 저장해 원본 바이트를 보존해야 한다 (#31)."""
    w = PdfWriter()
    pages = w.reserve()
    helv = g.simple_font(w)
    page_num = w.reserve()
    sig_value = w.add(b"<< /Type /Sig /Filter /Adobe.PPKLite /SubFilter /adbe.pkcs7.detached "
                      b"/ByteRange [0 0 0 0] /Contents <" + b"00" * 64 + b"> /M (D:20260101000000Z) >>")
    widget = w.add(b"<< /Type /Annot /Subtype /Widget /FT /Sig /T (Signature1) /V %d 0 R /F 132 "
                   b"/Rect [0 0 0 0] /P %d 0 R >>" % (sig_value, page_num))
    c = w.stream(b"", content(_label(72, 720, 18, "Signed document (dummy signature)"),
                              _label(72, 690, 12, "Saving must be incremental to keep the signature bytes.")))
    kids = [g.page(w, pages, g.LETTER, c, _helv_resources(helv), annots=[widget], num=page_num)]
    g.pages_tree(w, pages, kids)
    root = g.catalog(w, pages, b" /AcroForm << /Fields [%d 0 R] /SigFlags 3 >>" % widget)
    info = g.info_dict(w, "Signed document (dummy signature)")
    return w.write(root=root, info=info, file_id=g.file_id_for("signed-dummy.pdf"))


def _dummy_signature(w: PdfWriter) -> int:
    """가짜 서명 사전(/Type /Sig) — 암호학적으로 유효하지 않다."""
    return w.add(b"<< /Type /Sig /Filter /Adobe.PPKLite /SubFilter /adbe.pkcs7.detached "
                 b"/ByteRange [0 0 0 0] /Contents <" + b"00" * 64 + b"> /M (D:20260101000000Z) >>")


def make_signature_nested() -> bytes:
    """부모 필드(form, /FT /Sig 를 자식이 상속) 아래 서명된 칸 1개 + 빈 서명 칸 1개 (#165).
    PDFium FPDF_GetSignatureCount 는 최상위 부모만 세고 그 값(/V)은 없어 놓친다 — 서명 판정은 1."""
    w = PdfWriter()
    pages = w.reserve()
    helv = g.simple_font(w)
    page_num = w.reserve()
    parent = w.reserve()
    sig_value = _dummy_signature(w)
    signed = w.add(b"<< /Type /Annot /Subtype /Widget /Parent %d 0 R /T (signed) /V %d 0 R /F 132 "
                   b"/Rect [72 600 272 640] /P %d 0 R >>" % (parent, sig_value, page_num))
    blank = w.add(b"<< /Type /Annot /Subtype /Widget /Parent %d 0 R /T (blank) /F 4 "
                  b"/Rect [72 540 272 580] /P %d 0 R >>" % (parent, page_num))
    w.set(parent, b"<< /FT /Sig /T (form) /Kids [%d 0 R %d 0 R] >>" % (signed, blank))
    c = w.stream(b"", content(_label(72, 720, 18, "Nested signature fields"),
                              _label(72, 690, 12, "form.signed has a (dummy) value, form.blank is empty.")))
    kids = [g.page(w, pages, g.LETTER, c, _helv_resources(helv), annots=[signed, blank], num=page_num)]
    g.pages_tree(w, pages, kids)
    root = g.catalog(w, pages, b" /AcroForm << /Fields [%d 0 R] /SigFlags 3 >>" % parent)
    info = g.info_dict(w, "Nested signature fields")
    return w.write(root=root, info=info, file_id=g.file_id_for("signature-nested.pdf"))


def make_signature_ur3() -> bytes:
    """서명 칸 없이 /Perms /UR3(Reader 확장 기능, 가짜 서명 사전)만 (#165). 비증분 저장하면 Reader 가
    확장 기능을 끄므로 서명 문서로 본다 — 서명 판정 1, PDFium FPDF_GetSignatureCount 0."""
    w = PdfWriter()
    pages = w.reserve()
    helv = g.simple_font(w)
    ur3 = _dummy_signature(w)
    c = w.stream(b"", content(_label(72, 720, 18, "Usage rights signature (/Perms /UR3)"),
                              _label(72, 690, 12, "No signature field. Saving must be incremental.")))
    kids = [g.page(w, pages, g.LETTER, c, _helv_resources(helv))]
    g.pages_tree(w, pages, kids)
    root = g.catalog(w, pages, b" /Perms << /UR3 %d 0 R >>" % ur3)
    info = g.info_dict(w, "Usage rights signature")
    return w.write(root=root, info=info, file_id=g.file_id_for("signature-ur3.pdf"))


def make_perm_modify_only() -> bytes:
    """내용 수정(비트 4)만 허용, 주석(비트 6)·조립 없음 — 텍스트 도구 게이트 테스트 (#45)."""
    return make_simple(encrypt=g.Encryption("", "owner", permissions=-3896), title="Permissions: modify contents only",
                       file_id_name="perm-modify-only.pdf")


def make_perm_assemble_only() -> bytes:
    # 소유자 암호만(R3). P=-12: 내용 수정(비트 4)만 금지, 쪽 조립(비트 11)·주석(비트 6) 허용 → 쪽 회전 가능
    return make_simple(encrypt=g.Encryption("", "owner", permissions=-12), title="Permissions: assemble only",
                       file_id_name="perm-assemble-only.pdf")


def make_perm_no_assemble() -> bytes:
    # 소유자 암호만(R3). P=-1028: 쪽 조립(비트 11)만 금지 → 쪽 회전 불가 (내용 수정 비트 4 는 허용)
    return make_simple(encrypt=g.Encryption("", "owner", permissions=-1028), title="Permissions: no assembly",
                       file_id_name="perm-no-assemble.pdf")


def make_perm_no_extract() -> bytes:
    # 소유자 암호만(R3). P=-17: 복사·추출(비트 5)만 금지 → 다른 문서로 쪽을 가져가는 삽입 소스가 될 수 없다
    return make_simple(encrypt=g.Encryption("", "owner", permissions=-17), title="Permissions: no extraction",
                       file_id_name="perm-no-extract.pdf")


def make_outline_cycle() -> bytes:
    """악성 목차: 형제 순환(B /Next A), 자식 자기 참조(A /First A), 깊이 40 체인(B 아래).
    뷰어는 무한 루프·스택 오버플로 없이 유한한 항목만 보여야 한다."""
    w = PdfWriter()
    pages = w.reserve()
    helv = g.simple_font(w)
    kids = []
    for i in range(2):
        c = w.stream(b"", content(_label(72, 720, 18, f"Outline cycle test - page {i + 1}")))
        kids.append(g.page(w, pages, g.LETTER, c, _helv_resources(helv)))
    g.pages_tree(w, pages, kids)
    outlines = w.reserve()
    a = w.reserve()
    b = w.reserve()
    chain = [w.reserve() for _ in range(40)]
    w.set(a, b"<< /Title (A self child) /Parent %d 0 R /Next %d 0 R /First %d 0 R /Last %d 0 R /Count 1 "
             b"/Dest [%d 0 R /XYZ 0 792 0] >>" % (outlines, b, a, a, kids[0]))
    w.set(b, b"<< /Title (B sibling cycle) /Parent %d 0 R /Prev %d 0 R /Next %d 0 R /First %d 0 R /Last %d 0 R "
             b"/Count 1 /Dest [%d 0 R /XYZ 0 792 0] >>" % (outlines, a, a, chain[0], chain[0], kids[1]))
    for i, num in enumerate(chain):
        parent = b if i == 0 else chain[i - 1]
        child = b" /First %d 0 R /Last %d 0 R /Count 1" % (chain[i + 1], chain[i + 1]) if i + 1 < len(chain) else b""
        w.set(num, b"<< /Title (Depth %d) /Parent %d 0 R%s /Dest [%d 0 R /XYZ 0 700 0] >>"
              % (i + 1, parent, child, kids[1]))
    w.set(outlines, b"<< /Type /Outlines /First %d 0 R /Last %d 0 R /Count 2 >>" % (a, b))
    root = g.catalog(w, pages, b" /Outlines %d 0 R /PageMode /UseOutlines" % outlines)
    info = g.info_dict(w, "Malicious outline (cycles, deep chain)")
    return w.write(root=root, info=info, file_id=g.file_id_for("outline-cycle.pdf"))


def make_transparency() -> bytes:
    w = PdfWriter()
    pages = w.reserve()
    helv = g.simple_font(w)
    gs = w.add(b"<< /Type /ExtGState /CA 0.5 /ca 0.5 >>")
    k = 0.5523

    def circle(cx: float, cy: float, r: float) -> str:
        return (f"{fmt(cx + r)} {fmt(cy)} m "
                f"{fmt(cx + r)} {fmt(cy + k * r)} {fmt(cx + k * r)} {fmt(cy + r)} {fmt(cx)} {fmt(cy + r)} c "
                f"{fmt(cx - k * r)} {fmt(cy + r)} {fmt(cx - r)} {fmt(cy + k * r)} {fmt(cx - r)} {fmt(cy)} c "
                f"{fmt(cx - r)} {fmt(cy - k * r)} {fmt(cx - k * r)} {fmt(cy - r)} {fmt(cx)} {fmt(cy - r)} c "
                f"{fmt(cx + k * r)} {fmt(cy - r)} {fmt(cx + r)} {fmt(cy - k * r)} {fmt(cx + r)} {fmt(cy)} c f")

    c = w.stream(b"", content(
        _label(72, 740, 18, "Transparency test (ca = 0.5)"),
        "q /GS0 gs",
        "1 0 0 rg " + circle(240, 520, 110),
        "0 0.7 0 rg " + circle(340, 520, 110),
        "0 0 1 rg " + circle(290, 430, 110),
        "Q",
    ))
    p = g.page(w, pages, g.LETTER, c, b"<< /Font << /F1 %d 0 R >> /ExtGState << /GS0 %d 0 R >> >>" % (helv, gs))
    g.pages_tree(w, pages, [p])
    root = g.catalog(w, pages)
    info = g.info_dict(w, "Transparency")
    return w.write(root=root, info=info, file_id=g.file_id_for("transparency.pdf"))


def make_pattern_bomb() -> bytes:
    """렌더 위험 (#121): 타일링 패턴 /XStep 0.001 은 PDFium 렌더가 끝나지 않는다 (pdf.js
    tiling-pattern-tiny-steps 와 같은 구조). 4쪽 — 1 정상(라벨 + 36pt 스텝 패턴), 2 폭탄 채우기,
    3 Form XObject 안의 폭탄, 4 Square 주석 외형(/AP) 안의 폭탄. 쪽 1 만 렌더할 수 있다."""
    w = PdfWriter()
    pages = w.reserve()
    helv = g.simple_font(w)
    cell = b"q 0 0 1 rg 0 0 18 18 re f Q"
    safe = w.stream(b"/PatternType 1 /PaintType 1 /TilingType 1 /BBox [0 0 36 36] /XStep 36 /YStep 36"
                    b" /Resources << >>", cell)
    bomb = w.stream(b"/PatternType 1 /PaintType 1 /TilingType 1 /BBox [0 0 612 792] /XStep 0.001"
                    b" /YStep 0.001 /Resources << >>", b"q 1 0 0 rg 500 700 100 80 re f Q")
    fill = "q /Pattern cs /P1 scn 72 72 468 648 re f Q"
    c1 = w.stream(b"", content(_label(72, 740, 18, "Pattern bomb test: page 1 is safe"), fill))
    p1 = g.page(w, pages, g.LETTER, c1,
                b"<< /Font << /F1 %d 0 R >> /Pattern << /P1 %d 0 R >> >>" % (helv, safe))
    c2 = w.stream(b"", content(fill))
    p2 = g.page(w, pages, g.LETTER, c2, b"<< /Pattern << /P1 %d 0 R >> >>" % bomb)
    form = w.stream(b"/Type /XObject /Subtype /Form /BBox [0 0 612 792] /Resources << /Pattern << /P1 %d 0 R >> >>"
                    % bomb, content(fill))
    c3 = w.stream(b"", content("q /Fx0 Do Q"))
    p3 = g.page(w, pages, g.LETTER, c3, b"<< /XObject << /Fx0 %d 0 R >> >>" % form)
    ap = w.stream(b"/Type /XObject /Subtype /Form /BBox [0 0 200 100] /Resources << /Pattern << /P1 %d 0 R >> >>"
                  % bomb, content("q /Pattern cs /P1 scn 0 0 200 100 re f Q"))
    annot = w.add(b"<< /Type /Annot /Subtype /Square /Rect [100 600 300 700] /F 4 /C [1 0 0]"
                  b" /AP << /N %d 0 R >> >>" % ap)
    c4 = w.stream(b"", content(_border(612, 792)))
    p4 = g.page(w, pages, g.LETTER, c4, b"<< >>", annots=[annot])
    g.pages_tree(w, pages, [p1, p2, p3, p4])
    root = g.catalog(w, pages)
    info = g.info_dict(w, "Pattern bomb")
    return w.write(root=root, info=info, file_id=g.file_id_for("pattern-bomb.pdf"))

# ----------------------------------------------------------------- 기존 텍스트 줄 수정 (#65)


def make_text_lines_basic(*, encrypt: g.Encryption | None = None, file_id_name: str = "text-lines-basic.pdf") -> bytes:
    """줄 단위 수정 회귀용: 평범한 줄, 자간·어간(Tc/Tw) 줄, 굵게 섞인 줄, 같은 BT 에서 Td 없이 이어지는 두 Tj(밀림),
    지울 줄, 공백만의 객체 뒤의 줄(순번), 보존 확인용 도형."""
    w = PdfWriter()
    pages = w.reserve()
    helv = g.simple_font(w)
    bold = g.simple_font(w, base="Helvetica-Bold")
    c = w.stream(b"", content(
        "BT /F1 14 Tf 72 700 Td (The quick brown fox jumps over the lazy dog) Tj ET",
        "BT /F1 12 Tf 0.5 Tc 2 Tw 72 670 Td (Spaced words with char and word spacing) Tj ET",
        "BT /F2 12 Tf 72 640 Td (Bold start) Tj ET",
        "BT /F1 12 Tf 140 640 Td (then regular end of the mixed line) Tj ET",
        "BT /F1 12 Tf 72 610 Td (Shifted one ) Tj (Shifted two) Tj ET",
        "BT /F1 12 Tf 72 580 Td (Delete me entirely) Tj ET",
        "BT /F1 12 Tf 72 550 Td (Hello world line) Tj ET",
        "BT /F1 12 Tf 72 520 Td [(Array) -500 (show line)] TJ ET",
        "BT /F1 12 Tf 14 TL 72 500 Td (Quote first) Tj (Quote second) ' 1 0.2 (Double quote third) \" ET",
        # 공백만의 객체(Quartz·Word 가 줄마다 수십 개): 추출 글은 비지만 PDFium 객체·qpdf 표시 연산자 모두에 든다 (#75 순번)
        "BT /F1 12 Tf 72 445 Td ( ) Tj ET",
        "BT /F1 12 Tf 80 445 Td (      ) Tj ET",
        "BT /F1 12 Tf 150 445 Td (After spaces line) Tj ET",
        "0 0 1 rg 72 360 200 80 re f",
        "1 0 0 RG 3 w 300 360 m 500 440 l S",
    ), compress=False)
    p = g.page(w, pages, g.LETTER, c, b"<< /Font << /F1 %d 0 R /F2 %d 0 R >> >>" % (helv, bold))
    g.pages_tree(w, pages, [p])
    root = g.catalog(w, pages)
    info = w.reserve()
    if encrypt is not None:
        w.encryptor = encrypt
        encrypt.prepare(g.file_id_for(file_id_name))
        w.set(info, b"<< /Title " + w.enc_text(info, "Text lines (encrypted)") + b" /Producer " + w.enc_text(info, "onpdf pdfgen")
              + b" /CreationDate " + w.enc_text(info, "D:20260101000000Z") + b" >>")
    else:
        g.info_dict(w, "Text lines for line editing", num=info)
    return w.write(root=root, info=info, file_id=g.file_id_for(file_id_name), encrypt=encrypt)


def make_text_lines_shifted() -> bytes:
    """순번이 밀린 콘텐츠(#393): 글꼴을 정하기 전의 Tj 는 qpdf 만 세고(PDFium 은 객체를 만들지 않는다), 피연산자가
    이름인 Tj 는 PDFium 만 센다 — 텍스트 객체 수는 같지만 첫 세 줄의 순번이 하나씩 어긋난다."""
    w = PdfWriter()
    pages = w.reserve()
    helv = g.simple_font(w)
    c = w.stream(b"", content(
        "BT 72 730 Td (No font yet) Tj ET",
        "BT /F1 12 Tf 72 700 Td (First visible line) Tj ET",
        "BT /F1 12 Tf 72 670 Td (Second visible line) Tj ET",
        "BT /F1 12 Tf 72 640 Td (Third visible line) Tj ET",
        "BT /F1 12 Tf 72 610 Td /Ghost Tj ET",
        "BT /F1 12 Tf 72 580 Td (Line after the shift) Tj ET",
    ), compress=False)
    p = g.page(w, pages, g.LETTER, c, b"<< /Font << /F1 %d 0 R >> >>" % helv)
    g.pages_tree(w, pages, [p])
    root = g.catalog(w, pages)
    info = w.reserve()
    g.info_dict(w, "Text lines with shifted ordinals", num=info)
    return w.write(root=root, info=info, file_id=g.file_id_for("text-lines-shifted.pdf"))


def make_text_lines_kern() -> bytes:
    """줄 폭 맞춤(#77): TJ 로 넓힌 줄, Tc 자간 줄, 끝 공백 줄, 음수 방향(좁힘) 커닝 줄, 보통 줄, 큰 자간 줄(한계),
    배열 문자열 하나인 TJ 줄(qpdf 치환 단위 테스트)."""
    w = PdfWriter()
    pages = w.reserve()
    helv = g.simple_font(w)
    c = w.stream(b"", content(
        # Tc 는 그래픽 상태라 BT/ET 를 넘어 남는다 → q/Q 로 줄마다 격리
        "q BT /F1 12 Tf 72 700 Td [(Kerned) -500 (wide) -500 (gaps) -500 (here)] TJ ET Q",
        "q BT /F1 12 Tf 2 Tc 72 670 Td (Char spaced line here) Tj ET Q",
        "q BT /F1 12 Tf 72 640 Td (Trailing spaces line          ) Tj ET Q",
        "q BT /F1 12 Tf 72 610 Td [(Ti) 80 (ght) 80 (ly) 80 ( kerned) 80 ( line)] TJ ET Q",
        "q BT /F1 12 Tf 72 580 Td (Plain line without spacing) Tj ET Q",
        "q BT /F1 12 Tf 20 Tc 72 550 Td (Huge spacing) Tj ET Q",
        "q BT /F1 12 Tf 72 520 Td [(Single array string)] TJ ET Q",
    ), compress=False)
    p = g.page(w, pages, g.LETTER, c, b"<< /Font << /F1 %d 0 R >> >>" % helv)
    g.pages_tree(w, pages, [p])
    root = g.catalog(w, pages)
    info = w.reserve()
    g.info_dict(w, "Text lines with kerning", num=info)
    return w.write(root=root, info=info, file_id=g.file_id_for("text-lines-kern.pdf"))


def make_text_lines_color() -> bytes:
    """색이 섞인 줄(#238): 같은 Helvetica 12pt 로 이어진 세 객체 가운데 `red` 만 빨강(채움 색).
    줄 수정은 줄 전체를 첫 객체 서식으로 다시 넣으므로 앱이 먼저 묻는다. 둘째 줄은 한 색(파랑)이라 섞이지 않았다.
    x 는 Helvetica 폭으로 이어 붙였다: "Plain " = 2501/1000*12 = 30.012, "red" = 1445/1000*12 = 17.34."""
    w = PdfWriter()
    pages = w.reserve()
    helv = g.simple_font(w)
    s = w.stream(b"", content(
        "BT /F1 12 Tf 72 700 Td (Plain ) Tj ET",
        "1 0 0 rg BT /F1 12 Tf 102.012 700 Td (red) Tj ET",
        "0 g BT /F1 12 Tf 119.352 700 Td ( word end) Tj ET",
        "0 0 1 rg BT /F1 12 Tf 72 660 Td (All blue line) Tj ET"))
    p = w.add(b"<< /Type /Page /Parent %d 0 R /MediaBox [0 0 612 792] /Contents %d 0 R "
              b"/Resources << /Font << /F1 %d 0 R >> >> >>" % (pages, s, helv))
    g.pages_tree(w, pages, [p])
    root = g.catalog(w, pages)
    info = w.reserve()
    g.info_dict(w, "Text line with a mixed fill color", num=info)
    return w.write(root=root, info=info, file_id=g.file_id_for("text-lines-color.pdf"))


def _embed_cid_font(w: PdfWriter, meta: dict, used: set[int], tag: str, family: str, *,
                    flags: int = 4, weight: int | None = None) -> int:
    """NotoSansKR 서브셋을 Type0/CIDFontType2(Identity-H)로 넣는다. 같은 바이트를 다른 이름으로 두 번
    넣으면 PDFium 은 서로 다른 글꼴로 본다 (#239 서식 구간 픽스처)."""
    ttf = FONT_TTF.read_bytes()
    font_file = w.stream(b"/Length1 %d" % len(ttf), ttf)
    gid_width = {v["gid"]: v["width"] for v in meta["glyphs"].values()}
    widths = b" ".join(b"%d [%d]" % (gid, gid_width[gid]) for gid in sorted(used))
    bbox = b" ".join(b"%d" % v for v in meta["bbox"])
    font_name = (tag + "+" + family).encode()
    weight_entry = b" /FontWeight %d" % weight if weight is not None else b""
    descriptor = w.add(
        b"<< /Type /FontDescriptor /FontName /%s /Flags %d /FontBBox [%s] /ItalicAngle 0 /Ascent %d "
        b"/Descent %d /CapHeight %d /StemV 80%s /FontFile2 %d 0 R >>"
        % (font_name, flags, bbox, meta["ascent"], meta["descent"], meta["cap_height"], weight_entry, font_file))
    cid_font = w.add(
        b"<< /Type /Font /Subtype /CIDFontType2 /BaseFont /%s "
        b"/CIDSystemInfo << /Registry (Adobe) /Ordering (Identity) /Supplement 0 >> "
        b"/FontDescriptor %d 0 R /DW 1000 /W [%s] /CIDToGIDMap /Identity >>" % (font_name, descriptor, widths))
    gid_char = sorted((v["gid"], ch) for ch, v in meta["glyphs"].items() if v["gid"] in used)
    bfchars = "\n".join("<%04X> <%s>" % (gid, ch.encode("utf-16-be").hex().upper()) for gid, ch in gid_char)
    tounicode = w.stream(b"", (
        "/CIDInit /ProcSet findresource begin\n12 dict begin\nbegincmap\n"
        "/CIDSystemInfo << /Registry (Adobe) /Ordering (UCS) /Supplement 0 >> def\n"
        "/CMapName /Adobe-Identity-UCS def\n/CMapType 2 def\n"
        "1 begincodespacerange\n<0000> <FFFF>\nendcodespacerange\n"
        f"{len(gid_char)} beginbfchar\n{bfchars}\nendbfchar\n"
        "endcmap\nCMapName currentdict /CMap defineresource pop\nend\nend\n").encode("latin-1"))
    return w.add(b"<< /Type /Font /Subtype /Type0 /BaseFont /%s /Encoding /Identity-H /DescendantFonts [%d 0 R] "
                 b"/ToUnicode %d 0 R >>" % (font_name, cid_font, tounicode))


def make_text_lines_runs() -> bytes:
    """서식 구간 보존(#239): 임베딩 한글 CID 글꼴로 만든 섞인 줄 세 개. 같은 NotoSansKR 서브셋을
    `/F0`(보통)·`/F1`(이름 `NotoSansKR-Bold`, /FontWeight 700, ForceBold)로 두 번 넣어 PDFium 이 다른
    글꼴로 보게 한다(원본 글꼴 재사용 경로). 1) 굵게 "한글 제목" + 위치 간격 + 보통 "메모 작성자"
    2) 12pt "첫째" + 16pt "둘째 셋째" 3) 검정 "테스트 " + 빨강 "빨강" + 검정 " 문서"
    4) 자간이 다른 굵게(0.8 Tc) "저장 열기" + 보통(1.5 Tc) "회전 쪽 입력" (#242). x 는 글리프 폭(+Tc)으로 이었다."""
    meta = _load_font_meta()

    def width(text: str, size: float) -> float:
        return sum(meta["glyphs"][ch]["width"] for ch in text) * size / 1000.0

    runs = [
        # (글꼴, 크기, 색 연산자, 글, y, 앞 간격)
        [("F1", 12, "0 g", "한글 제목", 700, 0.0), ("F0", 12, "0 g", "메모 작성자", 700, 6.0)],
        [("F0", 12, "0 g", "첫째", 660, 0.0), ("F0", 16, "0 g", "둘째 셋째", 660, 0.0)],
        [("F0", 12, "0 g", "테스트 ", 620, 0.0), ("F0", 12, "1 0 0 rg", "빨강", 620, 0.0),
         ("F0", 12, "0 g", " 문서", 620, 0.0)],
        # 4) 자간(Tc)을 준 굵게·보통 구간 (#242): 굵게 0.8 Tc, 보통 1.5 Tc
        [("F1", 12, "0 g", "저장 열기", 580, 0.0, 0.8), ("F0", 12, "0 g", "회전 쪽 입력", 580, 6.0, 1.5)],
    ]
    used: set[int] = set()
    ops = []
    for line in runs:
        x = 72.0
        for font, size, color, text, y, gap, *rest in line:
            tc = rest[0] if rest else 0.0
            x += gap
            hexs, gids = _cid_text(meta, text)
            used |= gids
            spacing = f"{tc} Tc " if tc else ""
            reset = " 0 Tc" if tc else ""
            ops.append(f"{color} BT /{font} {size} Tf {spacing}{x:.3f} {y} Td {hexs} Tj ET{reset}")
            x += width(text, size) + tc * len(text)
    w = PdfWriter()
    pages = w.reserve()
    regular = _embed_cid_font(w, meta, used, "ABCDEF", meta["family"])
    bold = _embed_cid_font(w, meta, used, "GHIJKL", meta["family"] + "-Bold", flags=4 | (1 << 18), weight=700)
    c = w.stream(b"", content(*ops))
    p = g.page(w, pages, g.LETTER, c, b"<< /Font << /F0 %d 0 R /F1 %d 0 R >> >>" % (regular, bold))
    g.pages_tree(w, pages, [p])
    root = g.catalog(w, pages)
    info = g.info_dict(w, "Text lines with format runs")
    return w.write(root=root, info=info, file_id=g.file_id_for("text-lines-runs.pdf"))


def make_text_lines_cells() -> bytes:
    """글자 수가 같은 수정(#394): TJ 커닝으로 열을 벌린 표 줄. 1) /F0 CID(Identity-H + ToUnicode) 16진 문자열
    2) /F1 단순 TrueType(WinAnsi, ToUnicode 없음) 리터럴 문자열 — 괄호·숫자를 8진·역슬래시로 적었다
    3) 같은 BT 에서 위치 연산자 없이 이어지는 두 TJ 4) 폭이 크게 다른 글자가 든 줄 5) Form XObject 안의 표 줄."""
    meta = _load_font_meta()
    used: set[int] = set()

    def cid(text: str) -> str:
        hexs, gids = _cid_text(meta, text)
        used.update(gids)
        return hexs

    ops = [
        f"BT /F0 12 Tf 72 700 Td [{cid('항목')} -4000 {cid('1200')} -3000 {cid('35')}] TJ ET",
        r"BT /F1 12 Tf 72 670 Td [(Item \(1\)) -2500 (12\0600) -2500 (3\65)] TJ ET",
        "BT /F1 12 Tf 72 640 Td [(Sum) -2500 (480)] TJ [(77) -2500 (91)] TJ ET",
        "BT /F1 12 Tf 72 610 Td [(ill) -2500 (900)] TJ ET",
    ]
    form_row = f"BT /F0 12 Tf 0 10 Td [{cid('전체')} -3000 {cid('640')}] TJ ET"
    cid("0123456789항목전체제목")
    w = PdfWriter()
    pages = w.reserve()
    f0 = _embed_cid_font(w, meta, used, "ABCDEF", meta["family"])
    ttf = FONT_TTF.read_bytes()
    font_file = w.stream(b"/Length1 %d" % len(ttf), ttf)
    bbox = b" ".join(b"%d" % v for v in meta["bbox"])
    simple_name = b"MNOPQR+" + meta["family"].encode() + b"-Latin"
    descriptor = w.add(
        b"<< /Type /FontDescriptor /FontName /%s /Flags 32 /FontBBox [%s] /ItalicAngle 0 /Ascent %d "
        b"/Descent %d /CapHeight %d /StemV 80 /FontFile2 %d 0 R >>"
        % (simple_name, bbox, meta["ascent"], meta["descent"], meta["cap_height"], font_file))
    widths = b" ".join(b"%d" % meta["glyphs"].get(chr(c), {"width": 0})["width"] for c in range(32, 127))
    f1 = w.add(b"<< /Type /Font /Subtype /TrueType /BaseFont /%s /Encoding /WinAnsiEncoding /FirstChar 32 "
               b"/LastChar 126 /Widths [%s] /FontDescriptor %d 0 R >>" % (simple_name, widths, descriptor))
    form = w.stream(b"/Type /XObject /Subtype /Form /BBox [0 0 400 40] /Matrix [1 0 0 1 2 3] "
                    b"/Resources << /Font << /F0 %d 0 R >> >>" % f0, form_row.encode("latin-1"))
    c = w.stream(b"", content(*ops, "q 1 0 0 1 70 560 cm /Fm0 Do Q", "0 0 1 rg 72 500 200 20 re f"), compress=False)
    p = g.page(w, pages, g.LETTER, c, b"<< /Font << /F0 %d 0 R /F1 %d 0 R >> /XObject << /Fm0 %d 0 R >> >>"
               % (f0, f1, form))
    g.pages_tree(w, pages, [p])
    root = g.catalog(w, pages)
    info = g.info_dict(w, "Table rows spaced with TJ kerning")
    return w.write(root=root, info=info, file_id=g.file_id_for("text-lines-cells.pdf"))


def make_text_paragraphs() -> bytes:
    """문단 리플로우(#248): 임베딩 NotoSansKR 서브셋(보통 /F0 · 굵게 /F1)과 비임베딩 Helvetica(/F2)로 만든
    문단들. 1) 영문 왼쪽 맞춤 4줄, 첫 줄 들여쓰기, 둘째 줄 가운데 굵은 낱말 2) 한글 양쪽 맞춤 3줄(공백 뒤 TJ
    로 폭을 채움, 마지막 줄 짧음) 3) 한글 왼쪽 맞춤 3줄 + 바로 아래 사각형(늘리면 겹침) 4) Helvetica 왼쪽
    맞춤 3줄(대체 글꼴 경로) 5) 가운데 정렬 3줄(문단 아님) 6) 두 단 — 같은 기준선의 왼쪽·오른쪽 2줄씩."""
    meta = _load_font_meta()
    size = 11

    def width(text: str) -> float:
        return sum(meta["glyphs"][ch]["width"] for ch in text) * size / 1000.0

    used: set[int] = set()
    ops: list[str] = []

    def show(font: str, x: float, y: float, text: str) -> None:
        hexs, gids = _cid_text(meta, text)
        used.update(gids)
        ops.append(f"BT /{font} {size} Tf {x:.3f} {y} Td {hexs} Tj ET")

    # 1) 영문 왼쪽 맞춤, 들여쓰기 18, 행간 15, 둘째 줄의 important 만 굵게
    left = 72.0
    show("F0", left + 18, 740, "The quick brown fox jumps over the lazy dog")
    head = "and this "
    show("F0", left, 725, head)
    show("F1", left + width(head), 725, "important")
    show("F0", left + width(head) + width("important"), 725, " word stays bold in the line")
    show("F0", left, 710, "while the paragraph wraps to the same width")
    show("F0", left, 695, "when text is added or removed.")

    # 2) 한글 양쪽 맞춤: 공백 뒤 TJ 로 줄 폭을 width_j 에 맞춘다
    lines_j = ["한글 텍스트 추가 검증 임베딩 왕복 객체 편집", "대한민국 서울특별시 메모 작성자 북마크 저장", "열기 회전 쪽"]
    width_j = max(width(t) for t in lines_j[:2]) + 14.0
    sp = "%04X" % meta["glyphs"][" "]["gid"]
    for i, text in enumerate(lines_j):
        y = 660 - 15 * i
        hexs, gids = _cid_text(meta, text)
        used.update(gids)
        if i == len(lines_j) - 1:
            ops.append(f"BT /F0 {size} Tf {left} {y} Td {hexs} Tj ET")
            continue
        spaces = text.count(" ")
        adjust = -(width_j - width(text)) / spaces * 1000.0 / size
        codes = [hexs[1 + k:5 + k] for k in range(0, len(hexs) - 2, 4)]
        parts, cur = [], ""
        for c in codes:
            cur += c
            if c == sp:
                parts.append(f"<{cur}> {adjust:.2f}")
                cur = ""
        parts.append(f"<{cur}>")
        ops.append(f"BT /F0 {size} Tf {left} {y} Td [{' '.join(parts)}] TJ ET")

    # 3) 한글 왼쪽 맞춤 + 바로 아래 사각형
    for i, text in enumerate(["첫째 둘째 셋째 장 절 항", "가나다라마바사 아자차카타파하", "안녕하세요 입니다"]):
        show("F0", left, 590 - 15 * i, text)
    ops.append("0.85 g 72 549 220 5 re f 0 g")

    # 4) Helvetica 왼쪽 맞춤 (비임베딩 — 대체 글꼴)
    for i, text in enumerate(["Plain Helvetica paragraph line one", "goes on to the second line here", "and ends."]):
        ops.append(f"BT /F2 {size} Tf {left} {510 - 15 * i} Td ({text}) Tj ET")

    # 5) 가운데 정렬 (문단 아님)
    for i, text in enumerate(["Centered title line", "a much longer centered subtitle line", "end"]):
        show("F0", 306 - width(text) / 2, 440 - 15 * i, text)

    # 6) 두 단
    for i, (a, b) in enumerate([("Left column first line", "Right column first line"), ("left column second", "right column second")]):
        show("F0", left, 370 - 15 * i, a)
        show("F0", 330, 370 - 15 * i, b)

    w = PdfWriter()
    pages = w.reserve()
    regular = _embed_cid_font(w, meta, used, "ABCDEF", meta["family"])
    bold = _embed_cid_font(w, meta, used, "GHIJKL", meta["family"] + "-Bold", flags=4 | (1 << 18), weight=700)
    helv = g.simple_font(w)
    c = w.stream(b"", content(*ops))
    p = g.page(w, pages, g.LETTER, c,
               b"<< /Font << /F0 %d 0 R /F1 %d 0 R /F2 %d 0 R >> >>" % (regular, bold, helv))
    g.pages_tree(w, pages, [p])
    root = g.catalog(w, pages)
    info = g.info_dict(w, "Paragraphs for reflow")
    return w.write(root=root, info=info, file_id=g.file_id_for("text-paragraphs.pdf"))


def make_text_paragraphs_flow() -> bytes:
    """문단 리플로우 2차(#252): 가운데·오른쪽 맞춤 문단과 아래 내용 내리기. 임베딩 NotoSansKR 서브셋(/F0)과
    비임베딩 Helvetica(/F2). 1) 왼쪽 문단 A(3줄, y 740~) 바로 아래 같은 단에 — 배율 0.5 CTM 안의 BT 하나로
    된 Helvetica 두 줄(Td 로 이어짐), 이미지 XObject, 칠한 사각형, 글이 든 Form XObject — 옆 단(x 360~)에
    두 줄. 아래 내용은 붙어 있고 그 밑은 큰 빈칸(내리기는 거기서 멈춘다) 2) 가운데 정렬 3줄 3) 오른쪽 정렬 3줄 4) 아래에 Text 주석이 있는 문단 C(사각형이 바짝 붙음) 5) 쪽
    아래 끝 문단 D + 바로 아래 쪽 끝 사각형(내리면 쪽 밖) 6) 오른쪽 정렬 숫자 열(공백 없음 — 문단 아님)."""
    meta = _load_font_meta()
    size = 11

    def width(text: str) -> float:
        return sum(meta["glyphs"][ch]["width"] for ch in text) * size / 1000.0

    used: set[int] = set()
    ops: list[str] = []

    def show(x: float, y: float, text: str) -> None:
        hexs, gids = _cid_text(meta, text)
        used.update(gids)
        ops.append(f"BT /F0 {size} Tf {x:.3f} {y} Td {hexs} Tj ET")

    left = 72.0
    # 1) 문단 A + 같은 단의 아래 내용 + 옆 단
    for i, text in enumerate(["The quick brown fox jumps over the lazy dog", "while the paragraph wraps to the width",
                              "when text is added or removed."]):
        show(left, 740 - 15 * i, text)
    ops.append("q 0.5 0 0 0.5 0 0 cm BT /F2 22 Tf 144 1380 Td (Helvetica line below the paragraph) Tj "
               "0 -30 Td (and its second line) Tj ET Q")
    ops.append("q 60 0 0 20 72 640 cm /Im1 Do Q")
    ops.append("0.8 0.2 0.2 rg 150 645 120 12 re f 0 g")
    ops.append("q 1 0 0 1 72 618 cm /Fm1 Do Q")
    for i, text in enumerate(["Right column first line", "right column second"]):
        show(360, 740 - 15 * i, text)
    # 2) 가운데 정렬
    for i, text in enumerate(["The quick brown fox jumps over", "the lazy dog when text is", "added"]):
        show(306 - width(text) / 2, 520 - 15 * i, text)
    # 3) 오른쪽 정렬 (오른쪽 끝 540)
    for i, text in enumerate(["The quick brown fox", "jumps over the lazy dog", "and ends."]):
        show(540 - width(text), 450 - 15 * i, text)
    # 4) 아래에 주석이 있는 문단 C
    for i, text in enumerate(["Paragraph with a note", "placed below it"]):
        show(left, 360 - 15 * i, text)
    ops.append("0.85 g 72 334 200 4 re f 0 g")
    # 5) 쪽 아래 끝 문단 D + 바로 아래 쪽 끝 사각형 (내리면 쪽 밖)
    for i, text in enumerate(["Paragraph at the bottom", "of this page"]):
        show(left, 50 - 15 * i, text)
    ops.append("0.85 g 72 10 200 10 re f 0 g")
    # 6) 숫자 열 (오른쪽 정렬, 공백 없음)
    for i, text in enumerate(["1,234", "56,789", "0"]):
        ops.append(f"BT /F2 {size} Tf {560 - len(text) * 6.1:.3f} {250 - 15 * i} Td ({text}) Tj ET")

    w = PdfWriter()
    pages = w.reserve()
    regular = _embed_cid_font(w, meta, used, "MNOPQR", meta["family"])
    helv = g.simple_font(w)
    pix = bytes((x * 16 + y * 8) % 256 for y in range(8) for x in range(16))
    img = w.stream("/Type /XObject /Subtype /Image /Width 16 /Height 8 /ColorSpace /DeviceGray "
                   "/BitsPerComponent 8", pix)
    form = w.stream(b"/Type /XObject /Subtype /Form /BBox [0 0 200 20] /Resources << /Font << /F2 %d 0 R >> >>" % helv,
                    content("BT /F2 9 Tf 2 6 Td (Form text below) Tj ET"))
    # 외형(AP)을 넣어 엔진마다 다른 기본 메모 아이콘을 그리지 않게 한다 (호환 렌더 비교)
    note_ap = w.stream(b"/Type /XObject /Subtype /Form /BBox [0 0 20 20]", content("1 0.85 0.2 rg 0 0 20 20 re f"))
    note = w.add(b"<< /Type /Annot /Subtype /Text /Rect [72 300 92 320] /Contents (note) /NM (note-1) /F 4 "
                 b"/AP << /N %d 0 R >> >>" % note_ap)
    c = w.stream(b"", content(*ops))
    p = g.page(w, pages, g.LETTER, c,
               b"<< /Font << /F0 %d 0 R /F2 %d 0 R >> /XObject << /Im1 %d 0 R /Fm1 %d 0 R >> >>"
               % (regular, helv, img, form), annots=[note])
    g.pages_tree(w, pages, [p])
    root = g.catalog(w, pages)
    info = g.info_dict(w, "Paragraphs for reflow (alignment, push below)")
    return w.write(root=root, info=info, file_id=g.file_id_for("text-paragraphs-flow.pdf"))


def make_text_paragraphs_table() -> bytes:
    """표 열과 빈 줄 없는 문단(#353). 임베딩 NotoSansKR 서브셋(/F0) 11pt. 1) 이름·값 표 — 왼쪽 열은 한 낱말
    이름(Company·CEO·Founded·Employees·Address·Homepage), 오른쪽 열은 짧은 값, 행간 24(2.2em — 칸 여백)로
    일정해 왼쪽 정렬 문단처럼 보이지만 줄이 꽉 차지 않거나 같은 기준선에 옆 열이 있다(문단 아님) 2) 들여쓰기·빈 줄 없이 이어지는 두 문단 — 폭 300 에서
    탐욕 줄바꿈, 문단 끝 줄은 짧다(그 줄에서 나뉜다) 3) 가운데 정렬 두 줄 제목 36pt(문단 아님) 4) 파란 띠 위 흰 글."""
    meta = _load_font_meta()
    size = 11

    def width(text: str) -> float:
        return sum(meta["glyphs"][ch]["width"] for ch in text) * size / 1000.0

    used: set[int] = set()
    ops: list[str] = []

    def show(x: float, y: float, text: str) -> None:
        hexs, gids = _cid_text(meta, text)
        used.update(gids)
        ops.append(f"BT /F0 {size} Tf {x:.3f} {y} Td {hexs} Tj ET")

    rows = [("Company", "OnPdf Labs Inc."), ("CEO", "Kim Minchul"), ("Founded", "March 1999"),
            ("Employees", "158"), ("Address", "Seoul, Korea"), ("Homepage", "http://example.com")]
    for i, (label, value) in enumerate(rows):
        show(72, 740 - 24 * i, label)
        show(180, 740 - 24 * i, value)

    def wrap(text: str, room: float) -> list[str]:
        lines: list[str] = []
        line = ""
        for word in text.split(" "):
            trial = f"{line} {word}" if line else word
            if line and width(trial) > room:
                lines.append(line)
                line = word
            else:
                line = trial
        lines.append(line)
        return lines

    first = wrap("The quick brown fox jumps over the lazy dog while the paragraph wraps to the width "
                 "of its column and keeps going for a few more lines until it ends.", 300)
    second = wrap("Another paragraph starts right below without a blank line or an indent and it also "
                  "wraps to the same width so only the short last line tells them apart.", 300)
    for i, text in enumerate(first + second):
        show(72, 560 - 15 * i, text)
    # 3) 가운데 정렬 두 줄 제목 (36pt) — 짧은 첫 줄, 긴 둘째 줄. 다음 첫 낱말이 앞 줄에 안 들어가지만
    #    줄바꿈이 아니다
    big = 36
    for i, text in enumerate(["ONPDF LABS", "COMPANY PROFILE"]):
        hexs, gids = _cid_text(meta, text)
        used.update(gids)
        x = 306 - width(text) * big / size / 2
        ops.append(f"BT /F0 {big} Tf {x:.3f} {300 - 45 * i} Td {hexs} Tj ET")
    # 4) 파란 띠 위 흰 글 — 문서 위 편집기의 바탕이 흰 종이면 글이 보이지 않았다
    hexs, gids = _cid_text(meta, "Vision")
    used.update(gids)
    ops.append("0.3 0.55 0.85 rg 60 120 200 40 re f")
    ops.append(f"1 1 1 rg BT /F0 {size} Tf 120 136 Td {hexs} Tj ET 0 0 0 rg")

    w = PdfWriter()
    pages = w.reserve()
    regular = _embed_cid_font(w, meta, used, "STUVWX", meta["family"])
    c = w.stream(b"", content(*ops))
    p = g.page(w, pages, g.LETTER, c, b"<< /Font << /F0 %d 0 R >> >>" % regular)
    g.pages_tree(w, pages, [p])
    root = g.catalog(w, pages)
    info = g.info_dict(w, "Table columns and back-to-back paragraphs")
    return w.write(root=root, info=info, file_id=g.file_id_for("text-paragraphs-table.pdf"))


def make_text_lines_split() -> bytes:
    """줄 폭·수술(#81): /Contents 배열이 피연산자와 연산자 사이에서 나뉜다 (Word·LiveCycle 식). 1쪽 3 스트림:
    A 는 `(Split operands line)` 로 끝나고 B 가 `Tj ET` 로 시작, B 는 `[(Arr) -200 (ay split)]` 로 끝나고 C 가 `TJ ET` 로 시작."""
    w = PdfWriter()
    pages = w.reserve()
    helv = g.simple_font(w)
    s1 = w.stream(b"", content("BT /F1 12 Tf 72 700 Td (Split operands line)"), compress=False)
    s2 = w.stream(b"", content("Tj ET", "BT /F1 12 Tf 72 670 Td [(Arr) -200 (ay split)]"), compress=False)
    s3 = w.stream(b"", content("TJ ET", "BT /F1 12 Tf 72 640 Td (Whole line here) Tj ET", "0 0 1 rg 72 500 100 40 re f"),
                  compress=False)
    p = w.add(b"<< /Type /Page /Parent %d 0 R /MediaBox [0 0 612 792] /Contents [%d 0 R %d 0 R %d 0 R] "
              b"/Resources << /Font << /F1 %d 0 R >> >> >>" % (pages, s1, s2, s3, helv))
    g.pages_tree(w, pages, [p])
    root = g.catalog(w, pages)
    info = w.reserve()
    g.info_dict(w, "Text lines split across content streams", num=info)
    return w.write(root=root, info=info, file_id=g.file_id_for("text-lines-split.pdf"))


def make_text_lines_basic_enc() -> bytes:
    return make_text_lines_basic(encrypt=g.Encryption("user", "owner"), file_id_name="text-lines-basic-enc.pdf")


def make_text_lines_form() -> bytes:
    """Form XObject 안의 줄(1단계 — 편집 가능)과 Form 안 Form 의 줄(2단계 — 불가), 쪽 직속 줄, 이미지 하나."""
    w = PdfWriter()
    pages = w.reserve()
    helv = g.simple_font(w)
    nested = w.stream(b"/Type /XObject /Subtype /Form /BBox [0 0 612 792] /Resources << /Font << /F1 %d 0 R >> >>" % helv,
                      content("BT /F1 12 Tf 72 560 Td (Nested form line stays) Tj ET"))
    form = w.stream(b"/Type /XObject /Subtype /Form /BBox [0 0 612 792] "
                    b"/Resources << /Font << /F1 %d 0 R >> /XObject << /Fm2 %d 0 R >> >>" % (helv, nested),
                    content("BT /F1 12 Tf 72 640 Td (Inside form first line) Tj ET",
                            "BT /F1 12 Tf 72 620 Td (Inside form second line) Tj ET",
                            "/Fm2 Do"))
    # 2×2 회색 이미지 (보존 확인)
    image = w.stream(b"/Type /XObject /Subtype /Image /Width 2 /Height 2 /ColorSpace /DeviceGray /BitsPerComponent 8",
                     bytes([40, 200, 200, 40]))
    c = w.stream(b"", content(
        "BT /F1 14 Tf 72 700 Td (Page level line above the form) Tj ET",
        "/Fm1 Do",
        "q 100 0 0 60 400 500 cm /Im1 Do Q",
        "BT /F1 12 Tf 72 480 Td (Page level line below the form) Tj ET",
    ), compress=False)
    p = g.page(w, pages, g.LETTER, c,
               b"<< /Font << /F1 %d 0 R >> /XObject << /Fm1 %d 0 R /Im1 %d 0 R >> >>" % (helv, form, image))
    # 2쪽: /Contents 배열이 BT 안에서 나뉜다 (스트림 경계를 넘는 밀림 검사) — 앞 스트림의 Tj 를 지우면 뒤 스트림의 Tj 가 밀린다
    s1 = w.stream(b"", content("BT /F1 12 Tf 72 700 Td (Split one) Tj"), compress=False)
    s2 = w.stream(b"", content("(Split two) Tj ET", "BT /F1 12 Tf 72 670 Td (Second page plain line) Tj ET"), compress=False)
    p2 = w.add(b"<< /Type /Page /Parent %d 0 R /MediaBox [0 0 612 792] /Contents [%d 0 R %d 0 R] "
               b"/Resources << /Font << /F1 %d 0 R >> >> >>" % (pages, s1, s2, helv))
    # 3·4쪽: 같은 Form 을 두 쪽이 그린다 (직접 /Resources) — 그 안의 줄은 공유 Form 이라 고칠 수 없다
    shared = w.stream(b"/Type /XObject /Subtype /Form /BBox [0 0 612 792] /Resources << /Font << /F1 %d 0 R >> >>" % helv,
                      content("BT /F1 12 Tf 72 700 Td (Shared form line on two pages) Tj ET"))
    shared_c = w.stream(b"", content("/FmS Do"), compress=False)
    shared_res = b"<< /Font << /F1 %d 0 R >> /XObject << /FmS %d 0 R >> >>" % (helv, shared)
    p3 = g.page(w, pages, g.LETTER, shared_c, shared_res)
    p4 = g.page(w, pages, g.LETTER, shared_c, shared_res)
    g.pages_tree(w, pages, [p, p2, p3, p4])
    root = g.catalog(w, pages)
    info = g.info_dict(w, "Text lines inside form XObjects")
    return w.write(root=root, info=info, file_id=g.file_id_for("text-lines-form.pdf"))


def make_redact_ocr() -> bytes:
    """리댁션(#207): 쪽 절반을 덮는 회색 그라데이션 이미지 XObject + 그 위 보이지 않는(3 Tr) OCR 줄 2개 +
    보이는 줄 1개. 숨은 글이 리댁션으로 지워지고, 이미지는 옵션에 따라 통째로 지워진다(whole_images)."""
    w = PdfWriter()
    pages = w.reserve()
    helv = g.simple_font(w)
    width, height = 64, 48
    px = bytearray(width * height)
    for y in range(height):
        for x in range(width):
            px[y * width + x] = 60 + (x * 3) % 160
    image = w.stream(b"/Type /XObject /Subtype /Image /Width %d /Height %d /ColorSpace /DeviceGray /BitsPerComponent 8"
                     % (width, height), bytes(px))
    c = w.stream(b"", content(
        "q 468 0 0 360 72 360 cm /Im1 Do Q",
        "BT /F1 14 Tf 3 Tr 90 660 Td (Invisible OCR line one) Tj ET",
        "BT /F1 14 Tf 3 Tr 90 630 Td (Invisible OCR line two) Tj ET",
        "BT /F1 12 Tf 0 Tr 72 300 Td (Visible line below the scan) Tj ET",
    ), compress=False)
    p = g.page(w, pages, g.LETTER, c, b"<< /Font << /F1 %d 0 R >> /XObject << /Im1 %d 0 R >> >>" % (helv, image))
    g.pages_tree(w, pages, [p])
    root = g.catalog(w, pages)
    info = g.info_dict(w, "Redaction: scan with hidden OCR text")
    return w.write(root=root, info=info, file_id=g.file_id_for("redact-ocr.pdf"))


def make_redact_image() -> bytes:
    """리댁션(#207) 이미지: 쪽 0 은 /Im1(좌상)·/Im2(우하) Do + 인라인 이미지 + 줄 하나 + Form 1단계 안의
    이미지·줄; 쪽 1 은 /Im1 을 다시 그린다(공유 — 쪽 0 에서 지워도 /XObject 항목·스트림이 남는다)."""
    w = PdfWriter()
    pages = w.reserve()
    helv = g.simple_font(w)
    im1 = w.stream(b"/Type /XObject /Subtype /Image /Width 2 /Height 2 /ColorSpace /DeviceGray /BitsPerComponent 8",
                   bytes([40, 200, 200, 40]))
    im2 = w.stream(b"/Type /XObject /Subtype /Image /Width 2 /Height 2 /ColorSpace /DeviceRGB /BitsPerComponent 8",
                   bytes([255, 0, 0, 0, 255, 0, 0, 0, 255, 255, 255, 0]))
    im3 = w.stream(b"/Type /XObject /Subtype /Image /Width 2 /Height 2 /ColorSpace /DeviceGray /BitsPerComponent 8",
                   bytes([0, 128, 128, 0]))
    form = w.stream(b"/Type /XObject /Subtype /Form /BBox [0 0 612 792] "
                    b"/Resources << /Font << /F1 %d 0 R >> /XObject << /Im3 %d 0 R >> >>" % (helv, im3),
                    content("q 80 0 0 40 72 120 cm /Im3 Do Q",
                            "BT /F1 12 Tf 200 130 Td (Form line beside the form image) Tj ET"))
    c = w.stream(b"", content(
        "q 120 0 0 80 72 640 cm /Im1 Do Q",
        "q 120 0 0 80 400 300 cm /Im2 Do Q",
        "q 60 0 0 60 300 500 cm BI /W 2 /H 2 /CS /G /BPC 8 /F /AHx ID 28c8c828> EI Q",
        "BT /F1 12 Tf 72 560 Td (Page line between the images) Tj ET",
        "/Fm1 Do",
    ), compress=False)
    p0 = g.page(w, pages, g.LETTER, c,
                b"<< /Font << /F1 %d 0 R >> /XObject << /Im1 %d 0 R /Im2 %d 0 R /Fm1 %d 0 R >> >>" % (helv, im1, im2, form))
    c1 = w.stream(b"", content("q 120 0 0 80 72 640 cm /Im1 Do Q",
                               "BT /F1 12 Tf 72 560 Td (Second page draws the shared image) Tj ET"), compress=False)
    p1 = g.page(w, pages, g.LETTER, c1, b"<< /Font << /F1 %d 0 R >> /XObject << /Im1 %d 0 R >> >>" % (helv, im1))
    g.pages_tree(w, pages, [p0, p1])
    root = g.catalog(w, pages)
    info = g.info_dict(w, "Redaction: images, inline image, shared XObject")
    return w.write(root=root, info=info, file_id=g.file_id_for("redact-image.pdf"))


def make_image_order() -> bytes:
    """이미지 순서 바꾸기(#331): 쪽 0 은 닫히지 않은 `.5 0 0 -.5 0 792 cm`(Chrome 이 만든 PDF 형태)으로 끝나는
    두 스트림, 쪽 1 은 쪽 전체를 흰색으로 칠하는 배경(맨 뒤로 보낸 이미지가 가려진다)."""
    w = PdfWriter()
    pages = w.reserve()
    helv = g.simple_font(w)
    res = b"<< /Font << /F1 %d 0 R >> >>" % helv
    a = w.stream(b"", content(".5 0 0 -.5 0 792 cm", "0.8 0.2 0.2 rg 200 400 300 200 re f"), compress=False)
    b = w.stream(b"", content("0 g BT /F1 28 Tf 1 0 0 -1 144 200 Tm (Unclosed matrix page) Tj ET"), compress=False)
    p0 = g.page(w, pages, g.LETTER, a, res)
    w.set(p0, b"<< /Type /Page /Parent %d 0 R /MediaBox [0 0 612 792] /Contents [%d 0 R %d 0 R] /Resources %s >>"
          % (pages, a, b, res))
    c = w.stream(b"", content("1 g 0 0 612 792 re f",
                              "0 g BT /F1 14 Tf 72 700 Td (White background page) Tj ET"), compress=False)
    p1 = g.page(w, pages, g.LETTER, c, res)
    g.pages_tree(w, pages, [p0, p1])
    root = g.catalog(w, pages)
    info = g.info_dict(w, "Image order: unclosed matrix and white background")
    return w.write(root=root, info=info, file_id=g.file_id_for("image-order.pdf"))


def make_original_images() -> bytes:
    """원본 이미지 옮기기·크기·삭제(#463). 쪽 0: 0) 보통 `q cm Do Q` 1) 이미지 안쪽만 보이는 자기 클립 2) 인라인
    이미지 3)·4) 사각형과 함께 쓰는 한 클립 안의 두 이미지 5) q 로 감싸지 않은 배율 안의 이미지. 쪽 1 은 /Rotate 90
    에 좌우로 뒤집힌 이미지와 30° 돌린 이미지. 쪽 2·3 은 콘텐츠 스트림을 함께 쓴다."""
    w = PdfWriter()
    pages = w.reserve()
    helv = g.simple_font(w)
    px = bytearray()
    for y in range(30):
        for x in range(40):
            px += bytes((220, 40 + y * 4, 40)) if x < 20 else bytes((40, 60 + x * 4, 200 if y < 15 else 90))
    img = w.stream(b"/Type /XObject /Subtype /Image /Width 40 /Height 30 /ColorSpace /DeviceRGB /BitsPerComponent 8",
                   bytes(px))
    res = b"<< /Font << /F1 %d 0 R >> /XObject << /Im1 %d 0 R >> >>" % (helv, img)
    gray = "".join("%02X" % (40 + 12 * k) for k in range(16))
    c0 = w.stream(b"", content(
        "BT /F1 14 Tf 0.5 Tc 72 720 Td (Original images stay put) Tj ET",
        "q 120 0 0 90 72 600 cm /Im1 Do Q",
        "q 250 610 80 60 re W n q 120 0 0 90 230 600 cm /Im1 Do Q Q",
        f"q 60 0 0 60 400 600 cm BI /W 4 /H 4 /CS /G /BPC 8 /F /AHx ID {gray}> EI Q",
        "q 72 400 400 120 re W n",
        "q 100 0 0 100 80 410 cm /Im1 Do Q",
        "q 100 0 0 100 340 410 cm /Im1 Do Q",
        "0 0.6 0.9 0.1 k 200 420 100 60 re f Q",
        "q 0.5 0 0 0.5 0 0 cm 200 0 0 150 600 300 cm /Im1 Do 0.01 0 0 0.01 0 0 cm Q",
        "0.2 0.4 0.8 RG 3 w 72 90 m 540 90 l S"), compress=False)
    p0 = g.page(w, pages, g.LETTER, c0, res)
    c1 = w.stream(b"", content(
        "BT /F1 14 Tf 72 700 Td (Rotated page) Tj ET",
        "q -100 0 0 80 300 500 cm /Im1 Do Q",
        "q 103.923 60 -40 69.282 300 200 cm /Im1 Do Q"), compress=False)
    p1 = w.add(b"<< /Type /Page /Parent %d 0 R /MediaBox [0 0 612 792] /Rotate 90 /Contents %d 0 R /Resources %s >>"
               % (pages, c1, res))
    shared = w.stream(b"", content("q 100 0 0 80 72 600 cm /Im1 Do Q"), compress=False)
    p2 = g.page(w, pages, g.LETTER, shared, res)
    p3 = g.page(w, pages, g.LETTER, shared, res)
    g.pages_tree(w, pages, [p0, p1, p2, p3])
    root = g.catalog(w, pages)
    info = g.info_dict(w, "Original images with clips, inline data and rotation")
    return w.write(root=root, info=info, file_id=g.file_id_for("original-images.pdf"))


def make_text_move() -> bytes:
    """원본 글 옮기기(#465). 쪽 0: 보통 줄, 띄어쓰기 없이 붙여 쓴 연산자, 한 BT 에서 이어지는 두 Tj 와 다음 줄, 커닝 수로 벌린 두 칸, ' 와 "
    연산자, 자기 클립이 있는 칸, 사각형과 함께 쓰는 클립 안의 칸, Tz·Ts·Tm 배율, 공백 폭. 쪽 1 은 /Rotate 90,
    쪽 2 는 Form 안의 글."""
    w = PdfWriter()
    pages = w.reserve()
    helv = g.simple_font(w)
    res = b"<< /Font << /F1 %d 0 R >> >>" % helv
    c0 = w.stream(b"", content(
        "BT /F1 12 Tf 72 720 Td (Plain line) Tj ET",
        "BT/F1 12 Tf 320 720 Td[(Tight)]TJ(er)Tj 0 -30 Td[(Packed)]TJ ET",
        "BT /F1 12 Tf 72 680 Td (First ) Tj (second part) Tj 0 -30 Td (Next row) Tj ET",
        "BT /F1 12 Tf 72 610 Td (Name) Tj [-15000] TJ (Value) Tj ET",
        "BT /F1 12 Tf 30 TL 72 580 Td (Alpha row) Tj (Beta row) ' 2 0.3 (Gamma row here) \" ET",
        "q 70 470 120 20 re W n BT /F1 12 Tf 72 476 Td (Own cell) Tj ET Q",
        "q 300 470 200 20 re W n BT /F1 12 Tf 302 476 Td (Shared cell) Tj ET 0.2 0.6 0.2 rg 460 474 20 8 re f Q",
        "q 2 0 0 2 0 0 cm BT /F1 1 Tf 80 Tz 0.2 Ts 7 0 0 7 36 215 Tm (Scaled text) Tj ET Q",
        "0.8 0.2 0.2 RG 2 w 72 400 m 540 400 l S"), compress=False)
    p0 = g.page(w, pages, g.LETTER, c0, res)
    c1 = w.stream(b"", content("BT /F1 14 Tf 0 1 -1 0 300 200 Tm (Upright on a rotated page) Tj ET"),
                  compress=False)
    p1 = w.add(b"<< /Type /Page /Parent %d 0 R /MediaBox [0 0 612 792] /Rotate 90 /Contents %d 0 R /Resources %s >>"
               % (pages, c1, res))
    form = w.stream(b"/Type /XObject /Subtype /Form /BBox [0 0 300 40] /Resources %s" % res,
                    content("BT /F1 12 Tf 4 10 Td (Text inside a form) Tj ET"))
    c2 = w.stream(b"", content("q 1 0 0 1 72 600 cm /Fm0 Do Q"), compress=False)
    p2 = g.page(w, pages, g.LETTER, c2, b"<< /XObject << /Fm0 %d 0 R >> >>" % form)
    g.pages_tree(w, pages, [p0, p1, p2])
    root = g.catalog(w, pages)
    info = g.info_dict(w, "Original text with continued runs, quotes and clips")
    return w.write(root=root, info=info, file_id=g.file_id_for("text-move.pdf"))


def make_redact_marked() -> bytes:
    """리댁션(#207 리뷰 F1·F4): 대체 문자열이 붙은 마크 콘텐츠 — 인라인 /ActualText, 이름 자원
    /Properties(/ActualText·/Alt), 구조 트리(MCID → StructElem 과 조상의 /ActualText·/Alt) — 와 Tm 으로
    90° 돌린 가로 글. 지운 뒤 대체 문자열이 파일에 남지 않고 돌린 글도 글리프 단위로 지워져야 한다."""
    w = PdfWriter()
    pages = w.reserve()
    pnum = w.reserve()
    helv = g.simple_font(w)
    struct_root = w.reserve()
    p_elem = w.reserve()
    span_elem = w.reserve()
    w.set(span_elem, b"<< /Type /StructElem /S /Span /P %d 0 R /Pg %d 0 R /K 0 "
                     b"/ActualText (Secret struct text) /Alt (Alt struct) >>" % (p_elem, pnum))
    w.set(p_elem, b"<< /Type /StructElem /S /P /P %d 0 R /Pg %d 0 R /K [%d 0 R] "
                  b"/ActualText (Parent secret) >>" % (struct_root, pnum, span_elem))
    w.set(struct_root, b"<< /Type /StructTreeRoot /K [%d 0 R] /ParentTree << /Nums [0 [%d 0 R]] >> >>"
                       % (p_elem, span_elem))
    c = w.stream(b"", content(
        "/Span << /ActualText (Secret inline text) >> BDC",
        "BT /F1 14 Tf 72 700 Td (Inline alt line) Tj ET",
        "EMC",
        "/Span /P1 BDC",
        "BT /F1 14 Tf 72 660 Td (Named alt line) Tj ET",
        "EMC",
        "/P << /MCID 0 >> BDC",
        "BT /F1 14 Tf 72 620 Td (Tagged struct line) Tj ET",
        "EMC",
        "BT /F1 14 Tf 0 1 -1 0 500 300 Tm (Rotated line text) Tj ET",
        "BT /F1 14 Tf 72 580 Td (Plain line stays) Tj ET",
    ), compress=False)
    res = (b"<< /Font << /F1 %d 0 R >> /Properties << /P1 << /ActualText (Secret named text) "
           b"/Alt (Alt named) /MCID 7 >> >> >>" % helv)
    g.page(w, pages, g.LETTER, c, res, num=pnum, extra=b"/StructParents 0")
    g.pages_tree(w, pages, [pnum])
    root = g.catalog(w, pages, b"/StructTreeRoot %d 0 R /MarkInfo << /Marked true >>" % struct_root)
    info = g.info_dict(w, "Redaction: alternate text and rotated text")
    return w.write(root=root, info=info, file_id=g.file_id_for("redact-marked.pdf"))


def make_redact_shared() -> bytes:
    """리댁션(#207) 공유 콘텐츠: 두 쪽의 /Contents 가 같은 스트림 객체를 가리킨다(생성 문서의 템플릿 쪽).
    한 쪽을 수술하면 다른 쪽도 같은 글리프를 잃으므로 거절(shared-content)해야 한다."""
    w = PdfWriter()
    pages = w.reserve()
    helv = g.simple_font(w)
    c = w.stream(b"", content(
        "BT /F1 14 Tf 72 700 Td (Shared content line on both pages) Tj ET",
        "BT /F1 12 Tf 72 660 Td (Second shared line) Tj ET",
    ), compress=False)
    res = b"<< /Font << /F1 %d 0 R >> >>" % helv
    p0 = g.page(w, pages, g.LETTER, c, res)
    p1 = g.page(w, pages, g.LETTER, c, res)
    g.pages_tree(w, pages, [p0, p1])
    root = g.catalog(w, pages)
    info = g.info_dict(w, "Redaction: content stream shared by two pages")
    return w.write(root=root, info=info, file_id=g.file_id_for("redact-shared.pdf"))


def make_redact_quote() -> bytes:
    """리댁션(#207) 글리프 분할: 50 Tz·Tw·Tc 줄, 커닝 TJ, '·" 연산자, 같은 BT 에서 Td 없이 이어지는 두 Tj
    (끝 구간 tail_adjust), 임베딩 CID 한글 줄(Identity-H), Type3 줄."""
    meta = _load_font_meta()
    w = PdfWriter()
    pages = w.reserve()
    helv = g.simple_font(w)
    g1 = w.stream(b"", content("600 0 0 0 500 700 d1", "50 0 400 700 re f"))
    g2 = w.stream(b"", content("600 0 0 0 500 700 d1", "50 0 400 350 re f"))
    t3_tounicode = w.stream(b"", (
        "/CIDInit /ProcSet findresource begin\n12 dict begin\nbegincmap\n"
        "/CIDSystemInfo << /Registry (Adobe) /Ordering (UCS) /Supplement 0 >> def\n"
        "/CMapName /Adobe-Identity-UCS def\n/CMapType 2 def\n"
        "1 begincodespacerange\n<00> <FF>\nendcodespacerange\n"
        "2 beginbfchar\n<41> <0041>\n<42> <0042>\nendbfchar\n"
        "endcmap\nCMapName currentdict /CMap defineresource pop\nend\nend\n").encode("latin-1"))
    t3 = w.add(b"<< /Type /Font /Subtype /Type3 /FontBBox [0 0 600 700] /FontMatrix [0.001 0 0 0.001 0 0] "
               b"/CharProcs << /g1 %d 0 R /g2 %d 0 R >> /Encoding << /Type /Encoding /Differences [65 /g1 /g2] >> "
               b"/FirstChar 65 /LastChar 66 /Widths [600 600] /Resources << >> /ToUnicode %d 0 R >>" % (g1, g2, t3_tounicode))
    text = "한글 텍스트 줄"
    hexs, used = _cid_text(meta, text)
    ttf = FONT_TTF.read_bytes()
    font_file = w.stream(b"/Length1 %d" % len(ttf), ttf)
    gid_width = {v["gid"]: v["width"] for v in meta["glyphs"].values()}
    widths = b" ".join(b"%d [%d]" % (gid, gid_width[gid]) for gid in sorted(used))
    bbox = b" ".join(b"%d" % v for v in meta["bbox"])
    font_name = b"ABCDEF+" + meta["family"].encode()
    descriptor = w.add(
        b"<< /Type /FontDescriptor /FontName /%s /Flags 4 /FontBBox [%s] /ItalicAngle 0 /Ascent %d "
        b"/Descent %d /CapHeight %d /StemV 80 /FontFile2 %d 0 R >>"
        % (font_name, bbox, meta["ascent"], meta["descent"], meta["cap_height"], font_file))
    cid_font = w.add(
        b"<< /Type /Font /Subtype /CIDFontType2 /BaseFont /%s "
        b"/CIDSystemInfo << /Registry (Adobe) /Ordering (Identity) /Supplement 0 >> "
        b"/FontDescriptor %d 0 R /DW 1000 /W [%s] /CIDToGIDMap /Identity >>" % (font_name, descriptor, widths))
    gid_char = sorted((v["gid"], ch) for ch, v in meta["glyphs"].items() if v["gid"] in used)
    bfchars = "\n".join("<%04X> <%s>" % (gid, ch.encode("utf-16-be").hex().upper()) for gid, ch in gid_char)
    tounicode = w.stream(b"", (
        "/CIDInit /ProcSet findresource begin\n12 dict begin\nbegincmap\n"
        "/CIDSystemInfo << /Registry (Adobe) /Ordering (UCS) /Supplement 0 >> def\n"
        "/CMapName /Adobe-Identity-UCS def\n/CMapType 2 def\n"
        "1 begincodespacerange\n<0000> <FFFF>\nendcodespacerange\n"
        f"{len(gid_char)} beginbfchar\n{bfchars}\nendbfchar\n"
        "endcmap\nCMapName currentdict /CMap defineresource pop\nend\nend\n").encode("latin-1"))
    type0 = w.add(b"<< /Type /Font /Subtype /Type0 /BaseFont /%s /Encoding /Identity-H /DescendantFonts [%d 0 R] "
                  b"/ToUnicode %d 0 R >>" % (font_name, cid_font, tounicode))
    c = w.stream(b"", content(
        "BT /F1 14 Tf 50 Tz 2 Tw 0.5 Tc 72 720 Td (Narrow spaced words in this line) Tj ET",
        "BT /F1 14 Tf 72 690 Td [(Kern) -500 (ing A) 250 (rray)] TJ ET",
        "BT /F1 12 Tf 14 TL 72 660 Td (Quote first) Tj (Quote second) ' 1 0.2 (Double quote) \" ET",
        "BT /F1 12 Tf 72 600 Td (abc) Tj (def) Tj ET",
        f"BT /F0 18 Tf 72 560 Td {hexs} Tj ET",
        "BT /T3 24 Tf 72 510 Td (ABAB) Tj ET",
        "BT /F1 12 Tf 72 470 Td (Plain line that stays) Tj ET",
    ), compress=False)
    p = g.page(w, pages, g.LETTER, c, b"<< /Font << /F1 %d 0 R /T3 %d 0 R /F0 %d 0 R >> >>" % (helv, t3, type0))
    g.pages_tree(w, pages, [p])
    root = g.catalog(w, pages)
    info = g.info_dict(w, "Redaction: glyph-level show operator splitting")
    return w.write(root=root, info=info, file_id=g.file_id_for("redact-quote.pdf"))


def make_text_lines_type3() -> bytes:
    """Type3 글꼴 줄(ToUnicode 있음 — 원본 글꼴 재사용 불가 → 대체 글꼴)과 임베딩 CID 한글 줄(서브셋 밖 글자는 대체)."""
    meta = _load_font_meta()
    w = PdfWriter()
    pages = w.reserve()
    helv = g.simple_font(w)
    g1 = w.stream(b"", content("600 0 0 0 500 700 d1", "50 0 400 700 re f"))
    g2 = w.stream(b"", content("600 0 0 0 500 700 d1", "50 0 400 350 re f"))
    t3_tounicode = w.stream(b"", (
        "/CIDInit /ProcSet findresource begin\n12 dict begin\nbegincmap\n"
        "/CIDSystemInfo << /Registry (Adobe) /Ordering (UCS) /Supplement 0 >> def\n"
        "/CMapName /Adobe-Identity-UCS def\n/CMapType 2 def\n"
        "1 begincodespacerange\n<00> <FF>\nendcodespacerange\n"
        "2 beginbfchar\n<41> <0041>\n<42> <0042>\nendbfchar\n"
        "endcmap\nCMapName currentdict /CMap defineresource pop\nend\nend\n").encode("latin-1"))
    t3 = w.add(b"<< /Type /Font /Subtype /Type3 /FontBBox [0 0 600 700] /FontMatrix [0.001 0 0 0.001 0 0] "
               b"/CharProcs << /g1 %d 0 R /g2 %d 0 R >> /Encoding << /Type /Encoding /Differences [65 /g1 /g2] >> "
               b"/FirstChar 65 /LastChar 66 /Widths [600 600] /Resources << >> /ToUnicode %d 0 R >>" % (g1, g2, t3_tounicode))
    # 한글 CID 서브셋 글꼴 (korean-embedded 와 같은 조립)
    text = "한글 텍스트 줄"
    hexs, used = _cid_text(meta, text)
    # 행렬 배율 줄 (#141): `1 Tf` + `Tm 18` — 유효 크기 18. 같은 글리프 집합이라 used 는 그대로
    hexs_scaled, _ = _cid_text(meta, "줄 텍스트")
    ttf = FONT_TTF.read_bytes()
    font_file = w.stream(b"/Length1 %d" % len(ttf), ttf)
    gid_width = {v["gid"]: v["width"] for v in meta["glyphs"].values()}
    widths = b" ".join(b"%d [%d]" % (gid, gid_width[gid]) for gid in sorted(used))
    bbox = b" ".join(b"%d" % v for v in meta["bbox"])
    font_name = b"ABCDEF+" + meta["family"].encode()
    descriptor = w.add(
        b"<< /Type /FontDescriptor /FontName /%s /Flags 4 /FontBBox [%s] /ItalicAngle 0 /Ascent %d "
        b"/Descent %d /CapHeight %d /StemV 80 /FontFile2 %d 0 R >>"
        % (font_name, bbox, meta["ascent"], meta["descent"], meta["cap_height"], font_file))
    cid_font = w.add(
        b"<< /Type /Font /Subtype /CIDFontType2 /BaseFont /%s "
        b"/CIDSystemInfo << /Registry (Adobe) /Ordering (Identity) /Supplement 0 >> "
        b"/FontDescriptor %d 0 R /DW 1000 /W [%s] /CIDToGIDMap /Identity >>" % (font_name, descriptor, widths))
    gid_char = sorted((v["gid"], ch) for ch, v in meta["glyphs"].items() if v["gid"] in used)
    bfchars = "\n".join("<%04X> <%s>" % (gid, ch.encode("utf-16-be").hex().upper()) for gid, ch in gid_char)
    tounicode = w.stream(b"", (
        "/CIDInit /ProcSet findresource begin\n12 dict begin\nbegincmap\n"
        "/CIDSystemInfo << /Registry (Adobe) /Ordering (UCS) /Supplement 0 >> def\n"
        "/CMapName /Adobe-Identity-UCS def\n/CMapType 2 def\n"
        "1 begincodespacerange\n<0000> <FFFF>\nendcodespacerange\n"
        f"{len(gid_char)} beginbfchar\n{bfchars}\nendbfchar\n"
        "endcmap\nCMapName currentdict /CMap defineresource pop\nend\nend\n").encode("latin-1"))
    type0 = w.add(b"<< /Type /Font /Subtype /Type0 /BaseFont /%s /Encoding /Identity-H /DescendantFonts [%d 0 R] "
                  b"/ToUnicode %d 0 R >>" % (font_name, cid_font, tounicode))
    c = w.stream(b"", content(
        _label(72, 740, 12, "Type3 line below, Korean CID line further down"),
        "BT /T3 24 Tf 72 690 Td (ABAB) Tj ET",
        f"BT /F0 18 Tf 72 640 Td {hexs} Tj ET",
        "BT /F1 12 Tf 3 Tr 72 600 Td (Invisible OCR layer text) Tj ET",
        f"BT /F0 1 Tf 0 Tr 18 0 0 18 72 560 Tm {hexs_scaled} Tj ET",  # 앞 줄의 3 Tr 은 ET 뒤에도 남는다
    ), compress=False)
    p = g.page(w, pages, g.LETTER, c, b"<< /Font << /F1 %d 0 R /T3 %d 0 R /F0 %d 0 R >> >>" % (helv, t3, type0))
    g.pages_tree(w, pages, [p])
    root = g.catalog(w, pages)
    info = g.info_dict(w, "Type3 and Korean CID lines")
    return w.write(root=root, info=info, file_id=g.file_id_for("text-lines-type3.pdf"))


# ----------------------------------------------------------------- outline-edit (#256)


def make_outline_edit(page_count: int = 4) -> bytes:
    """목차 편집 픽스처: 원본 키 보존(색·굵게·사용자 키·이름 있는 목적지·GoTo·URI 액션)·닫힌 항목·한글 제목"""
    w = PdfWriter()
    pages = w.reserve()
    helv = g.simple_font(w)
    kids = []
    for i in range(page_count):
        c = w.stream(b"", content(_label(72, 720, 20, f"Outline edit - page {i + 1} of {page_count}"),
                                  _border(*g.LETTER)))
        kids.append(g.page(w, pages, g.LETTER, c, _helv_resources(helv)))
    g.pages_tree(w, pages, kids)

    outlines = w.reserve()
    ch1, s11, s12, ch2, s21, link = (w.reserve() for _ in range(6))
    w.set(ch1, b"<< /Title " + text_string("제 1 장 시작") + b" /Parent %d 0 R /First %d 0 R /Last %d 0 R"
          b" /Count 2 /Next %d 0 R /Dest [%d 0 R /XYZ 0 792 null] /C [1 0 0] /F 2 >>"
          % (outlines, s11, s12, ch2, kids[0]))
    w.set(s11, b"<< /Title (1.1 Named destination) /Parent %d 0 R /Next %d 0 R /Dest (sec11) >>" % (ch1, s12))
    w.set(s12, b"<< /Title (1.2 GoTo action) /Parent %d 0 R /Prev %d 0 R"
          b" /A << /S /GoTo /D [%d 0 R /FitH 700] >> >>" % (ch1, s11, kids[2]))
    w.set(ch2, b"<< /Title (Chapter 2) /Parent %d 0 R /Prev %d 0 R /Next %d 0 R /First %d 0 R /Last %d 0 R"
          b" /Count -1 /Dest [%d 0 R /XYZ 0 792 null] /OnPdfTest (keep) >>"
          % (outlines, ch1, link, s21, s21, kids[2]))
    w.set(s21, b"<< /Title (2.1 Last page) /Parent %d 0 R /Dest [%d 0 R /XYZ 0 400 null] >>" % (ch2, kids[3]))
    w.set(link, b"<< /Title (Link) /Parent %d 0 R /Prev %d 0 R /A << /S /URI /URI (https://example.com/) >> >>"
          % (outlines, ch2))
    # 보이는 항목: 장 1(열림) + 절 2 + 장 2(닫힘) + 링크 = 5
    w.set(outlines, b"<< /Type /Outlines /First %d 0 R /Last %d 0 R /Count 5 >>" % (ch1, link))
    names = w.add(b"<< /Dests << /Names [(sec11) [%d 0 R /XYZ 0 500 null]] >> >>" % kids[1])
    root = g.catalog(w, pages, b" /Outlines %d 0 R /Names %d 0 R /PageMode /UseOutlines" % (outlines, names))
    info = g.info_dict(w, "목차 편집 테스트")
    return w.write(root=root, info=info, file_id=g.file_id_for("outline-edit.pdf"))


# ----------------------------------------------------------------- deco-pages (#260)


def make_deco_pages() -> bytes:
    """쪽 꾸밈 픽스처: 세로 쪽, /Rotate 90 쪽, 가로 쪽, CropBox 가 MediaBox 안쪽으로 어긋난 쪽"""
    w = PdfWriter()
    pages = w.reserve()
    helv = g.simple_font(w)
    kids = []
    specs = [
        ((612, 792), 0, b"", "Portrait page"),
        ((612, 792), 90, b"", "Rotated 90 page"),
        ((792, 612), 0, b"", "Landscape page"),
        ((612, 792), 0, b" /CropBox [50 60 562 742]", "Cropped page"),
    ]
    for size, rotate, extra, label in specs:
        c = w.stream(b"", content(_label(80, size[1] - 150, 18, label), _border(*size)))
        kids.append(g.page(w, pages, size, c, _helv_resources(helv), rotate=rotate, extra=extra))
    g.pages_tree(w, pages, kids)
    root = g.catalog(w, pages)
    info = g.info_dict(w, "Page decorations test")
    return w.write(root=root, info=info, file_id=g.file_id_for("deco-pages.pdf"))


# ----------------------------------------------------------------- annotation-freetext (#390)


def make_annotation_lines() -> bytes:
    """다른 프로그램이 만든 선·화살표 주석 5종 (#391). ① ln-plain — /Line /LE [/None /ClosedArrow] /BS W 3 빨강
    + /IC + AP(선 + 삼각형) ② ln-dash — 점선 /BS /S /D /D [6 3] 파랑, /LE [/Circle /Square] + AP ③ ln-leader —
    지시선 /LL 12 /LLE 4 /Cap true (치수선, 수정 불가) + AP ④ pl-plain — /PolyLine 4점 초록 + AP ⑤ ln-noap —
    AP 없는 검정 선: PDFium 은 그리지 않는다(기준 PNG 에 없음). 색을 바꾸면 우리 AP 가 생긴다."""
    w = PdfWriter()
    pages = w.reserve()
    helv = g.simple_font(w)
    page_num = w.reserve()
    plain, dash, leader, poly, noap = (w.reserve() for _ in range(5))
    # ① 빨강 선 + 닫힌 화살표 머리 (끝점 300,700 방향 (228,50) 정규화 ≈ (0.977,0.214); 머리 길이 15)
    ap_plain = w.stream(b"/Type /XObject /Subtype /Form /BBox [56 634 316 716]",
                        content("1 0 0 RG 1 0 0 rg 3 w 0 J 0 j",
                                "72 650 m 285.3 696.8 l S",
                                "300 700 m 283.7 700.9 l 287.0 692.7 l h B"))
    w.set(plain, b"<< /Type /Annot /Subtype /Line /Rect [56 634 316 716] /F 4 /P %d 0 R /NM (ln-plain) "
          b"/L [72 650 300 700] /LE [/None /ClosedArrow] /BS << /W 3 >> /C [1 0 0] /IC [1 0 0] "
          b"/Contents (Red arrow) /T (reviewer) /M (D:20260101090000Z) /AP << /N %d 0 R >> >>" % (page_num, ap_plain))
    # ② 파랑 점선, 시작 원·끝 사각 (지름 12)
    ap_dash = w.stream(b"/Type /XObject /Subtype /Form /BBox [58 586 314 614]",
                       content("0 0 1 RG 0 0 1 rg 2 w 0 J 0 j [6 3] 0 d",
                               "78 600 m 294 600 l S",
                               "[] 0 d",
                               "78 600 m 78 603.3 75.3 606 72 606 c 68.7 606 66 603.3 66 600 c "
                               "66 596.7 68.7 594 72 594 c 75.3 594 78 596.7 78 600 c B",
                               "294 594 12 12 re B"))
    w.set(dash, b"<< /Type /Annot /Subtype /Line /Rect [58 586 314 614] /F 4 /P %d 0 R /NM (ln-dash) "
          b"/L [72 600 300 600] /LE [/Circle /Square] /BS << /W 2 /S /D /D [6 3] >> /C [0 0 1] "
          b"/Contents (Blue dashed) /AP << /N %d 0 R >> >>" % (page_num, ap_dash))
    # ③ 치수선: 지시선 /LL 12 (위로), /LLE 4, 캡션 — 우리 빌더가 못 그리므로 수정 불가
    ap_leader = w.stream(b"/Type /XObject /Subtype /Form /BBox [66 544 306 572] /Resources << /Font << /Helv %d 0 R >> >>" % helv,
                         content("0 0 0 RG 1 w 0 J 0 j",
                                 "72 562 m 300 562 l S",
                                 "72 550 m 72 566 l S 300 550 m 300 566 l S",
                                 "BT 0 0 0 rg /Helv 9 Tf 168 565 Td (12.3 cm) Tj ET"))
    w.set(leader, b"<< /Type /Annot /Subtype /Line /Rect [66 544 306 572] /F 4 /P %d 0 R /NM (ln-leader) "
          b"/L [72 550 300 550] /LL 12 /LLE 4 /Cap true /C [0 0 0] /BS << /W 1 >> "
          b"/Contents (12.3 cm) /AP << /N %d 0 R >> >>" % (page_num, ap_leader))
    # ④ 초록 폴리라인 4점
    ap_poly = w.stream(b"/Type /XObject /Subtype /Form /BBox [346 646 564 704]",
                       content("0 0.5 0 RG 2 w 0 J 0 j",
                               "350 650 m 420 700 l 490 650 l 560 700 l S"))
    w.set(poly, b"<< /Type /Annot /Subtype /PolyLine /Rect [346 646 564 704] /F 4 /P %d 0 R /NM (pl-plain) "
          b"/Vertices [350 650 420 700 490 650 560 700] /BS << /W 2 >> /C [0 0.5 0] "
          b"/Contents (Green polyline) /AP << /N %d 0 R >> >>" % (page_num, ap_poly))
    # ⑤ AP 없는 검정 선 — PDFium 이 그리지 않는다
    w.set(noap, b"<< /Type /Annot /Subtype /Line /Rect [346 596 564 604] /F 4 /P %d 0 R /NM (ln-noap) "
          b"/L [350 600 560 600] /C [0 0 0] /Contents (No appearance) >>" % page_num)
    c = w.stream(b"", content(
        _label(72, 740, 18, "Line annotations test"),
        _label(72, 710, 11, "Five lines made by other programs: arrow, dashed, dimension, polyline, no appearance."),
    ))
    g.page(w, pages, g.LETTER, c, _helv_resources(helv), annots=[plain, dash, leader, poly, noap], num=page_num)
    g.pages_tree(w, pages, [page_num])
    root = g.catalog(w, pages)
    info = g.info_dict(w, "Line annotations")
    return w.write(root=root, info=info, file_id=g.file_id_for("annotation-lines.pdf"))


def make_annotation_stamps() -> bytes:
    """다른 프로그램이 만든 도장(Stamp) 주석 3종 (#392). ① st-image — 64×32 RGB 이미지 XObject 를 그리는
    AP(왼쪽 초록·오른쪽 파랑) + /Name /Approved, 한글 /Contents ② st-vector — 벡터 경로 AP(파란 둥근 테두리 +
    대각선) + /Name /Draft + /CA 0.6 ③ st-name-only — /Name /Confidential 만 있고 AP 없음: 어느 뷰어도
    그리지 않는다(기준 PNG 에 없음, 이동·회전 불가). 셋 다 ours=false: 이동·크기·삭제만, 회전·불투명도 거절."""
    w = PdfWriter()
    pages = w.reserve()
    helv = g.simple_font(w)
    page_num = w.reserve()
    image, vector, name_only = (w.reserve() for _ in range(3))
    # ① 64×32 RGB: 왼쪽 절반 초록(0,160,0), 오른쪽 절반 파랑(0,0,200)
    px = bytearray()
    for _y in range(32):
        for x in range(64):
            px += bytes((0, 160, 0) if x < 32 else (0, 0, 200))
    img = w.stream(b"/Type /XObject /Subtype /Image /Width 64 /Height 32 /ColorSpace /DeviceRGB /BitsPerComponent 8",
                   bytes(px))
    ap_image = w.stream(b"/Type /XObject /Subtype /Form /BBox [0 0 128 64] /Resources << /XObject << /Im1 %d 0 R >> >>" % img,
                        content("q 128 0 0 64 0 0 cm /Im1 Do Q"))
    w.set(image, b"<< /Type /Annot /Subtype /Stamp /Rect [72 620 200 684] /F 4 /P %d 0 R /NM (st-image) "
          b"/Name /Approved /Contents " % page_num + text_string("승인 도장") + b" /T (reviewer) "
          b"/M (D:20260101090000Z) /AP << /N %d 0 R >> >>" % ap_image)
    # ② 벡터 AP: 파란 둥근 테두리 + 대각선 두 줄, /CA 0.6 (AP 안에 ExtGState 없음 — 뷰어가 /CA 를 곱한다)
    ap_vector = w.stream(b"/Type /XObject /Subtype /Form /BBox [0 0 160 64]",
                         content("0 0 1 RG 3 w 1 j",
                                 "8 1.5 m 152 1.5 l 156.4 1.5 158.5 3.6 158.5 8 c 158.5 56 l "
                                 "158.5 60.4 156.4 62.5 152 62.5 c 8 62.5 l 3.6 62.5 1.5 60.4 1.5 56 c "
                                 "1.5 8 l 1.5 3.6 3.6 1.5 8 1.5 c h S",
                                 "1.5 w 20 12 m 140 52 l S 20 52 m 140 12 l S"))
    w.set(vector, b"<< /Type /Annot /Subtype /Stamp /Rect [250 620 410 684] /F 4 /P %d 0 R /NM (st-vector) "
          b"/Name /Draft /CA 0.6 /Contents (Draft stamp) /AP << /N %d 0 R >> >>" % (page_num, ap_vector))
    # ③ 이름만 — AP 없음
    w.set(name_only, b"<< /Type /Annot /Subtype /Stamp /Rect [450 620 540 684] /F 4 /P %d 0 R /NM (st-name-only) "
          b"/Name /Confidential /Contents (Name only) >>" % page_num)
    c = w.stream(b"", content(
        _label(72, 740, 18, "Stamp annotations test"),
        _label(72, 710, 11, "Three stamps made by other programs: image, vector, name only."),
    ))
    g.page(w, pages, g.LETTER, c, _helv_resources(helv), annots=[image, vector, name_only], num=page_num)
    g.pages_tree(w, pages, [page_num])
    root = g.catalog(w, pages)
    info = g.info_dict(w, "Stamp annotations")
    return w.write(root=root, info=info, file_id=g.file_id_for("annotation-stamps.pdf"))


def make_annotation_freetext() -> bytes:
    """다른 프로그램이 만든 FreeText(텍스트 상자) 4종 (#390). ① AP 없는 보통 상자(NM ft-plain — /DA 빨강,
    /C 노랑, /BS W 2, /Q 1 가운데) ② 말풍선(ft-callout — /IT /FreeTextCallout + /CL, AP 없음) ③ 리치 텍스트
    (ft-rich — /RC + /DS, AP 없음) ④ Reader 식 AP 있는 상자(ft-ap — /BBox = /Rect, 채움 + Helv 글).
    PDFium 은 AP 없는 상자에 /Helv 자동 AP 를 만든다(스파이크 E1)."""
    w = PdfWriter()
    pages = w.reserve()
    helv = g.simple_font(w)
    page_num = w.reserve()
    plain, callout, rich, with_ap = (w.reserve() for _ in range(4))
    w.set(plain, b"<< /Type /Annot /Subtype /FreeText /Rect [72 600 300 650] /F 4 /P %d 0 R /NM (ft-plain) "
          b"/DA (1 0 0 rg /Helv 12 Tf) /C [1 1 0] /BS << /W 2 >> /Q 1 /CA 1 "
          b"/Contents (Plain text box) /T (reviewer) /M (D:20260101090000Z) >>" % page_num)
    w.set(callout, b"<< /Type /Annot /Subtype /FreeText /Rect [72 480 250 540] /F 4 /P %d 0 R /NM (ft-callout) "
          b"/DA (0 0 0 rg /Helv 11 Tf) /C [0.9 0.9 1] /IT /FreeTextCallout /CL [40 440 60 470 72 500] /LE /OpenArrow "
          b"/Contents (Callout box) >>" % page_num)
    w.set(rich, b"<< /Type /Annot /Subtype /FreeText /Rect [320 600 540 650] /F 4 /P %d 0 R /NM (ft-rich) "
          b"/DA (0 0 1 rg /Helv 12 Tf) /DS (font: Helvetica 12pt; color:#0000FF) "
          b"/RC (<?xml version=\"1.0\"?><body xmlns=\"http://www.w3.org/1999/xhtml\"><p>Rich text box</p></body>) "
          b"/Contents (Rich text box) >>" % page_num)
    # Reader 식: AP 가 쪽 좌표(/BBox = /Rect)로 채움 + 테두리 + Helv 글
    ap = w.stream(b"/Type /XObject /Subtype /Form /BBox [320 480 540 540] /Resources << /Font << /Helv %d 0 R >> >>" % helv,
                  content("0.85 1 0.85 rg 320 480 220 60 re f",
                          "0 0.5 0 RG 1 w 320.5 480.5 219 59 re S",
                          "BT 0 0.4 0 rg /Helv 12 Tf 324 523 Td (Box with appearance) Tj ET"))
    w.set(with_ap, b"<< /Type /Annot /Subtype /FreeText /Rect [320 480 540 540] /F 4 /P %d 0 R /NM (ft-ap) "
          b"/DA (0 0.4 0 rg /Helv 12 Tf) /C [0.85 1 0.85] /Contents (Box with appearance) "
          b"/AP << /N %d 0 R >> >>" % (page_num, ap))
    c = w.stream(b"", content(
        _label(72, 740, 18, "FreeText annotations test"),
        _label(72, 710, 11, "Four text boxes made by other programs: plain, callout, rich text, with appearance."),
    ))
    g.page(w, pages, g.LETTER, c, _helv_resources(helv), annots=[plain, callout, rich, with_ap], num=page_num)
    g.pages_tree(w, pages, [page_num])
    root = g.catalog(w, pages)
    info = g.info_dict(w, "FreeText annotations")
    return w.write(root=root, info=info, file_id=g.file_id_for("annotation-freetext.pdf"))


# ----------------------------------------------------------------- compress-images (#473)


def _photo(width: int, height: int, comps: int, seed: int, *, bits: int = 8) -> bytes:
    """사진처럼 부드러운 무늬 + 작은 잡음 (JPEG 이 Flate 보다 작아지는 그림). 16비트는 큰 끝."""
    import math
    rnd = g.lcg(seed)
    out = bytearray()
    for y in range(height):
        for x in range(width):
            base = 128 + 70 * math.sin(x / 23.0 + seed) * math.cos(y / 31.0)
            for c in range(comps):
                v = int(base + 40 * math.sin((x + y) / (17.0 + 5 * c)) + (next(rnd) % 5) - 2)
                v = max(0, min(255, v))
                out += bytes((v, v)) if bits == 16 else bytes((v,))
    return bytes(out)


def make_compress_images() -> bytes:
    """용량 줄이기(#473) 판정별 11쪽. 쪽 번호(1부터)와 기대(균형 225→150dpi):
    1 RGB 320² 를 1인치 (320dpi → 150px)  2 Gray 300² 를 1인치·0.5인치 (큰 자리 300dpi → 150px)
    3 RGB 240² + SMask 240² 를 0.5인치 (→ 75px, SMask 도)  4 CMYK 200² 를 0.5인치 (→ 75px)
    5 16비트 Gray 200² 를 0.5인치 (→ 75px, 8비트)  6 Form /Matrix 0.5 안 Gray 240² — 2인치 cm × 0.5 = 1인치
    (240dpi → 150px)  7 Indexed 64² 와 ImageMask 64² (건너뜀)  8 타일링 패턴 안 Gray 200² (크기 모름)
    9 도장 주석 AP 안 Gray 240² — /Rect 1인치 (→ 150px)  10 /UserUnit 2 쪽의 Gray 240² 를 1단위 (실제 2인치
    120dpi — 그대로)  11 Gray 72² 를 1인치 (72dpi — 그대로)."""
    w = PdfWriter()
    pages = w.reserve()
    kids = []

    def image(label: str, width: int, height: int, cs: bytes, data: bytes, bits: int = 8,
              extra: bytes = b"") -> int:
        # /Name 은 테스트가 사본에서 그림을 찾는 표 (qpdf 재작성이 객체 번호를 바꾼다)
        return w.stream(b"/Type /XObject /Subtype /Image /Name /%s /Width %d /Height %d /ColorSpace %s "
                        b"/BitsPerComponent %d%s" % (label.encode(), width, height, cs, bits, extra), data)

    def add(ops: str, xobjects: dict[str, int], *, extra: bytes = b"", res_extra: bytes = b"",
            annots: list[int] | None = None, num: int | None = None) -> int:
        xo = b" ".join(b"/%s %d 0 R" % (k.encode(), v) for k, v in xobjects.items())
        c = w.stream(b"", content(ops))
        res = b"<< /XObject << " + xo + b" >>" + res_extra + b" >>"
        return g.page(w, pages, g.LETTER, c, res, extra=extra, annots=annots, num=num)

    im1 = image("P1", 320, 320, b"/DeviceRGB", _photo(320, 320, 3, 1))
    kids.append(add("q 72 0 0 72 100 600 cm /Im1 Do Q", {"Im1": im1}))
    im2 = image("P2", 300, 300, b"/DeviceGray", _photo(300, 300, 1, 2))
    kids.append(add("q 72 0 0 72 100 600 cm /Im1 Do Q q 36 0 0 36 300 600 cm /Im1 Do Q", {"Im1": im2}))
    alpha = image("P3a", 240, 240, b"/DeviceGray", _photo(240, 240, 1, 3))
    im3 = image("P3", 240, 240, b"/DeviceRGB", _photo(240, 240, 3, 4), extra=b" /SMask %d 0 R" % alpha)
    kids.append(add("0.2 0.4 0.8 rg 90 590 56 56 re f q 36 0 0 36 100 600 cm /Im1 Do Q", {"Im1": im3}))
    im4 = image("P4", 200, 200, b"/DeviceCMYK", _photo(200, 200, 4, 5))
    kids.append(add("q 36 0 0 36 100 600 cm /Im1 Do Q", {"Im1": im4}))
    im5 = image("P5", 200, 200, b"/DeviceGray", _photo(200, 200, 1, 6, bits=16), bits=16)
    kids.append(add("q 36 0 0 36 100 600 cm /Im1 Do Q", {"Im1": im5}))
    im6 = image("P6", 240, 240, b"/DeviceGray", _photo(240, 240, 1, 7))
    form = w.stream(b"/Type /XObject /Subtype /Form /BBox [0 0 1 1] /Matrix [0.5 0 0 0.5 0 0] "
                    b"/Resources << /XObject << /Im1 %d 0 R >> >>" % im6, content("/Im1 Do"))
    kids.append(add("q 144 0 0 144 100 600 cm /Fm1 Do Q", {"Fm1": form}))
    palette = bytes(v for k in range(4) for v in (60 * k, 255 - 60 * k, 128))
    idx = bytes((x // 16 + y // 16) % 4 for y in range(64) for x in range(64))
    im7 = image("P7", 64, 64, b"[/Indexed /DeviceRGB 3 <%s>]" % palette.hex().upper().encode(), idx)
    bits = bytes(0xAA if (y // 8) % 2 else 0x55 for y in range(64) for _ in range(8))
    mask = w.stream(b"/Type /XObject /Subtype /Image /Name /P7m /Width 64 /Height 64 /ImageMask true /BitsPerComponent 1",
                    bits)
    kids.append(add("q 18 0 0 18 100 600 cm /Im1 Do Q 0.8 0.1 0.1 rg q 18 0 0 18 200 600 cm /Im2 Do Q",
                    {"Im1": im7, "Im2": mask}))
    im8 = image("P8", 200, 200, b"/DeviceGray", _photo(200, 200, 1, 8))
    pattern = w.stream(b"/Type /Pattern /PatternType 1 /PaintType 1 /TilingType 1 /BBox [0 0 36 36] "
                       b"/XStep 36 /YStep 36 /Resources << /XObject << /Im1 %d 0 R >> >>" % im8,
                       content("q 36 0 0 36 0 0 cm /Im1 Do Q"))
    c8 = w.stream(b"", content("/Pattern cs /P1 scn 100 600 144 72 re f"))
    kids.append(g.page(w, pages, g.LETTER, c8, b"<< /Pattern << /P1 %d 0 R >> >>" % pattern))
    im9 = image("P9", 240, 240, b"/DeviceGray", _photo(240, 240, 1, 9))
    ap = w.stream(b"/Type /XObject /Subtype /Form /BBox [0 0 100 100] /Resources << /XObject << /Im1 %d 0 R >> >>"
                  % im9, content("q 100 0 0 100 0 0 cm /Im1 Do Q"))
    page9 = w.reserve()
    stamp = w.add(b"<< /Type /Annot /Subtype /Stamp /Rect [100 600 172 672] /F 4 /NM (cmp-stamp) /Name /Approved "
                  b"/P %d 0 R /AP << /N %d 0 R >> >>" % (page9, ap))
    kids.append(add("", {}, annots=[stamp], num=page9))
    im10 = image("P10", 240, 240, b"/DeviceGray", _photo(240, 240, 1, 10))
    kids.append(add("q 72 0 0 72 100 300 cm /Im1 Do Q", {"Im1": im10}, extra=b"/UserUnit 2"))
    im11 = image("P11", 72, 72, b"/DeviceGray", _photo(72, 72, 1, 11))
    kids.append(add("q 72 0 0 72 100 600 cm /Im1 Do Q", {"Im1": im11}))
    g.pages_tree(w, pages, kids)
    root = g.catalog(w, pages)
    info = g.info_dict(w, "Compress images (#473)")
    return w.write(root=root, info=info, file_id=g.file_id_for("compress-images.pdf"))


def make_dark_paper() -> bytes:
    """어두운 종이(#479) 측정 쪽: 검은 글, 외곽선 글(검은 채움 경로), 흰 사각형 위 글, 진한 파랑 머리 위 흰 글,
    색 막대 5개(빨강·초록·파랑·노랑·연회색), 파란 글, 쪽 직속 그림(왼쪽 아래 72,80 180×135)과 Form XObject 안
    그림(오른쪽 아래 340,80 150×100). 그림은 흰 칸이 섞인 색 체크라 "원래 색" 을 픽셀로 비교할 수 있다."""
    w = PdfWriter()
    pages = w.reserve()
    helv = g.simple_font(w)
    px = bytearray()
    for y in range(48):
        for x in range(64):
            if (x // 8 + y // 8) % 2 == 0:
                px += bytes((255, 255, 255))
            else:
                px += bytes((40 + x * 3, 200 - y * 3, 60 + x + y))
    img = w.stream(b"/Type /XObject /Subtype /Image /Width 64 /Height 48 /ColorSpace /DeviceRGB /BitsPerComponent 8",
                   bytes(px))
    form = w.stream(b"/Type /XObject /Subtype /Form /BBox [0 0 150 100] /Matrix [1 0 0 1 340 80] "
                    b"/Resources << /XObject << /Im1 %d 0 R >> >>" % img,
                    content("q 150 0 0 100 0 0 cm /Im1 Do Q"), compress=False)
    res = b"<< /Font << /F1 %d 0 R >> /XObject << /Im1 %d 0 R /Fm1 %d 0 R >> >>" % (helv, img, form)
    outline = " ".join(f"{72 + i * 30} 650 6 40 re {72 + i * 30} 684 20 6 re" for i in range(12))
    c = w.stream(b"", content(
        "0 g BT /F1 24 Tf 72 720 Td (Plain black text 0123) Tj ET",
        f"0 g {outline} f",
        "1 g 72 480 468 120 re f",
        "0 g BT /F1 20 Tf 92 540 Td (Text on a white box) Tj ET",
        "0.08 0.16 0.47 rg 72 420 468 40 re f",
        "1 g BT /F1 18 Tf 92 432 Td (White header text) Tj ET",
        "0.86 0.16 0.16 rg 72 300 80 80 re f",
        "0.16 0.63 0.24 rg 170 300 80 80 re f",
        "0.16 0.31 0.86 rg 268 300 80 80 re f",
        "0.94 0.78 0.16 rg 366 300 80 80 re f",
        "0.9 0.9 0.9 rg 464 300 76 80 re f",
        "0.08 0.24 0.78 rg BT /F1 20 Tf 320 240 Td (Blue text) Tj ET",
        "q 180 0 0 135 72 80 cm /Im1 Do Q",
        "/Fm1 Do"), compress=False)
    p0 = g.page(w, pages, g.LETTER, c, res)
    g.pages_tree(w, pages, [p0])
    root = g.catalog(w, pages)
    info = g.info_dict(w, "Dark paper: text, outlined text, boxes, bars and pictures")
    return w.write(root=root, info=info, file_id=g.file_id_for("dark-paper.pdf"))

