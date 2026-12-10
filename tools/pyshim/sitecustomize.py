# SPDX-License-Identifier: MPL-2.0
# A Pillow without libraqm (this Mac's) refuses font features; fm1-base's gen_font.py asks for "tnum" (tabular
# digits). Without raqm, drop the features: the fonts come out with the font's own digit widths. Only on PYTHONPATH
# through build.sh, and only when raqm is missing; a Pillow with raqm is left alone.
try:
    from PIL import features, ImageFont, ImageDraw
    if not features.check("raqm"):
        def _drop(f):
            def g(*a, **k):
                k.pop("features", None)
                return f(*a, **k)
            return g
        ImageFont.FreeTypeFont.getbbox = _drop(ImageFont.FreeTypeFont.getbbox)
        ImageFont.FreeTypeFont.getlength = _drop(ImageFont.FreeTypeFont.getlength)
        ImageDraw.ImageDraw.text = _drop(ImageDraw.ImageDraw.text)
except Exception:
    pass
