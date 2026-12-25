#!/usr/bin/env python3
"""Статический патч ника в UnityFramework (v0.7.5).

Два инлайн-стора реального ника в SystemData.m_strRoleName (static_fields+0x980):
  on_Role_Init_SC      @0x12ea5d0  str x20, [x8, #0x980]
  on_Role_SetName_SC   @0x12fb124  str x20, [x8, #0x980]
заменяются на `b <stub>` в нулевом кармане __text (0xcd3140 / 0xcd3180).
Стаб (позиционно-независимый, только x9, который в обеих точках сразу мёртв):
  adrp x9, 0x9c83000
  str  x20, [x9, #0xf00]     ; __DATA-слот real  (0x9c83f00): сохраняет реальный указатель
  ldr  x9,  [x9, #0xf08]     ; __DATA-слот over  (0x9c83f08): указатель на наш Il2CppString
  cbz  x9, +8
  b    +8
  mov  x9, x20               ; over == null -> пропускаем реальный указатель
  str  x9, [x8, #0x980]      ; пишем в SystemData.m_strRoleName
  b    site+4

Слоты 0x9c83f00/0x9c83f08 лежат в хвосте __DATA (zero-fill после __common,
до конца сегмента 0x9c84000) — dylib пишет туда указатель, код игры не трогаем
в рантайме (TXM на iPhone 13 убивает процесс за исполнение изменённой страницы).
"""
import struct
import sys

S1 = 0x12ea5d0
S2 = 0x12fb124
C1 = 0xcd3140
C2 = 0xcd3180
SLOT_PAGE = 0x9c83000
SLOT_REAL_OFF = 0xf00
SLOT_OVER_OFF = 0xf08
ORIG_STORE = 0xf904c114  # str x20, [x8, #0x980]


def enc_b(pc, target):
    d = target - pc
    assert d % 4 == 0 and -(1 << 27) <= d < (1 << 27), (hex(pc), hex(target))
    return 0x14000000 | ((d >> 2) & 0x03FFFFFF)


def enc_adrp(pc, target_page, rd=9):
    imm = ((target_page & ~0xFFF) - (pc & ~0xFFF)) >> 12
    assert -(1 << 20) <= imm < (1 << 20), hex(imm)
    immlo = imm & 3
    immhi = (imm >> 2) & 0x7FFFF
    return 0x90000000 | (immlo << 29) | (immhi << 5) | rd


def enc_str_x(rt, rn, imm):
    assert imm % 8 == 0 and 0 <= imm < 0x8000
    return 0xF9000000 | ((imm >> 3) << 10) | (rn << 5) | rt


def enc_ldr_x(rt, rn, imm):
    assert imm % 8 == 0 and 0 <= imm < 0x8000
    return 0xF9400000 | ((imm >> 3) << 10) | (rn << 5) | rt


def make_stub(cave, site, over_slot_page):
    back = site + 4
    w = [
        enc_adrp(cave + 0x00, SLOT_PAGE, 9),
        enc_str_x(20, 9, SLOT_REAL_OFF),
        enc_ldr_x(9, 9, SLOT_OVER_OFF),
        0xB4000049,  # cbz x9, +8 (-> mov x9, x20)
        0x14000002,  # b +8 (-> str x9, [x8, #0x980])
        0xAA1403E9,  # mov x9, x20
        enc_str_x(9, 8, 0x980),
        enc_b(cave + 0x1C, back),
    ]
    return b"".join(struct.pack("<I", x) for x in w)


def main():
    path = sys.argv[1]
    d = bytearray(open(path, "rb").read())
    print(f"target: {path} ({len(d)} bytes)")

    # sanity: cardманы пустые
    for c in (C1, C2):
        if any(d[c:c + 0x20]):
            raise SystemExit(f"cave {c:#x} is not empty: {d[c:c+0x20].hex()}")

    for s, c in ((S1, C1), (S2, C2)):
        cur = struct.unpack_from("<I", d, s)[0]
        if cur == ORIG_STORE:
            d[s:s + 4] = struct.pack("<I", enc_b(s, c))
        else:
            raise SystemExit(f"site {s:#x} unexpected: {cur:#08x}")

    d[C1:C1 + 0x20] = make_stub(C1, S1, SLOT_PAGE)
    d[C2:C2 + 0x20] = make_stub(C2, S2, SLOT_PAGE)

    open(path, "wb").write(d)
    print("patched S1->C1, S2->C2")
    for s in (S1, S2):
        print(f"  site {s:#x}: {d[s:s+4].hex()}")
    for c in (C1, C2):
        print(f"  cave {c:#x}: {d[c:c+0x20].hex()}")


if __name__ == "__main__":
    main()
