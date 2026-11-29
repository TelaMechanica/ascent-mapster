import json, sys
from PIL import Image
root = sys.argv[1]            # .../picker_icons
dst  = sys.argv[2]            # output header path
man = json.load(open(root + "/manifest.json"))
styles = man["styles"]; tokens = man["tokens"]; sizes = man["sizes"]
L = []
w = L.append
w("/* GENERATED from picker_icons.zip by bake_icons.py -- do not edit by hand.")
w("   PNG alpha mattes (0|255) -> 1-byte-per-pixel on/off bitmaps the freestanding")
w("   producer blits, tinted per cell. Token order MUST match A_PICON_* ids. */")
w("#ifndef ASCENT_PICKER_ICONS_DATA_H")
w("#define ASCENT_PICKER_ICONS_DATA_H")
w('#include "ascent_types.h"')
w("#define A_PICON_NSTYLES %d" % len(styles))
w("#define A_PICON_NSIZES  %d" % len(sizes))
w("static const au16 A_PICON_SIZE_PX[%d] = {%s};" % (len(sizes), ",".join(map(str, sizes))))
w("static const char *const A_PICON_STYLE_NAME[%d] = {%s};"
  % (len(styles), ",".join('"%s"' % s for s in styles)))
tbl = []
for st in styles:
    trow = []
    for tok in tokens:
        zrow = []
        for sz in sizes:
            im = Image.open("%s/%s/%s_%d.png" % (root, st, tok, sz)).convert("RGBA")
            a = im.getchannel("A"); iw, ih = im.size
            nm = "PICON_%s_%s_%d" % (st, tok, sz)
            w("static const au8 %s[%d]={%s};"
              % (nm, iw * ih, ",".join("1" if v > 127 else "0" for v in a.getdata())))
            zrow.append((nm, iw, ih))
        trow.append(zrow)
    tbl.append(trow)
w("typedef struct { const au8 *px; au16 w, h; } a_picon_bitmap;")
w("static const a_picon_bitmap A_PICON_TABLE[%d][%d][%d] = {"
  % (len(styles), len(tokens), len(sizes)))
for si, st in enumerate(styles):
    w("  {")
    for ti, tok in enumerate(tokens):
        w("    {%s}," % ",".join("{%s,%d,%d}" % (n, iw, ih) for (n, iw, ih) in tbl[si][ti]))
    w("  },")
w("};")
w("#endif")
open(dst, "w").write("\n".join(L) + "\n")
print("styles", styles)
print("tokens", tokens, "(must equal A_PICON_ order eye..drone)")
print("wrote", dst)
