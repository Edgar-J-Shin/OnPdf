import sys, zlib, struct
def png(path):
    d = open(path, "rb").read(); assert d[:8] == b"\x89PNG\r\n\x1a\n"
    i, idat, W = 8, b"", 0
    while i < len(d):
        n, t = struct.unpack(">I4s", d[i:i+8]); c = d[i+8:i+8+n]; i += 12 + n
        if t == b"IHDR": W, H, bd, ct, _, _, il = struct.unpack(">IIBBBBB", c); assert bd == 8 and il == 0
        elif t == b"IDAT": idat += c
    bpp = {0: 1, 2: 3, 4: 2, 6: 4}[ct]; raw = zlib.decompress(idat); stride = W * bpp
    rows, prev, p = [], bytearray(stride), 0
    for y in range(H):
        f = raw[p]; line = bytearray(raw[p+1:p+1+stride]); p += 1 + stride
        for x in range(stride):
            a = line[x-bpp] if x >= bpp else 0; b = prev[x]; cc = prev[x-bpp] if x >= bpp else 0
            if f == 1: line[x] = (line[x] + a) & 255
            elif f == 2: line[x] = (line[x] + b) & 255
            elif f == 3: line[x] = (line[x] + (a + b) // 2) & 255
            elif f == 4:
                pa, pb, pc = abs(b - cc), abs(a - cc), abs(a + b - 2 * cc)
                pr = a if pa <= pb and pa <= pc else (b if pb <= pc else cc)
                line[x] = (line[x] + pr) & 255
        rows.append([line[k*bpp] if bpp < 3 else (line[k*bpp]+line[k*bpp+1]+line[k*bpp+2])//3 for k in range(W)])
        prev = line
    return rows
o, m = png(sys.argv[1]), png(sys.argv[2]); s = float(sys.argv[3])  # px per pt
H = len(o); cut = int(round((792 - 500) * s)); dy = int(round(40 * s))
bad = worst = 0
for y in range(H):
    for x in range(len(o[0])):
        exp = o[y][x] if y < cut else (255 if y < cut + dy else o[y - dy][x])
        dlt = abs(exp - m[y][x]); worst = max(worst, dlt)
        if dlt > 8: bad += 1
ink = sum(1 for r in o for v in r if v < 200)
print(f"{sys.argv[1]}: differing px {bad} (of ink {ink}), max delta {worst}")
