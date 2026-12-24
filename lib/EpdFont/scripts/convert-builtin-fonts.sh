#!/bin/bash

set -e

cd "$(dirname "$0")"

READER_FONT_STYLES=("Regular" "Italic" "Bold" "BoldItalic")
NOTOSANS_FONT_SIZES=(12 14 16 18)

for size in ${NOTOSANS_FONT_SIZES[@]}; do
  for style in ${READER_FONT_STYLES[@]}; do
    font_name="notosans_${size}_$(echo $style | tr '[:upper:]' '[:lower:]')"
    font_path="../builtinFonts/source/NotoSans/NotoSans-${style}.ttf"
    output_path="../builtinFonts/${font_name}.h"
    python fontconvert.py $font_name $size $font_path --2bit --compress --pnum --zopfli --force-autohint > $output_path
    echo "Generated $output_path"
  done
done

# Small panels (Murphy M3, LilyGo T-Deck Pro; about 130 PPI) build 5-10 pt reader
# cuts in place of 12-18 pt. Their panels are black and white, where every 2-bit
# ink level prints black, so --ink-floor 3 keeps the faint stroke edges that the
# default floor drops from such small glyphs.
SMALL_PANEL_FONT_SIZES=(5 6 7 8 9 10)

for size in ${SMALL_PANEL_FONT_SIZES[@]}; do
  for style in ${READER_FONT_STYLES[@]}; do
    font_name="notosans_${size}_$(echo $style | tr '[:upper:]' '[:lower:]')"
    font_path="../builtinFonts/source/NotoSans/NotoSans-${style}.ttf"
    output_path="../builtinFonts/${font_name}.h"
    python fontconvert.py $font_name $size $font_path --2bit --compress --pnum --zopfli --force-autohint --ink-floor 3 > $output_path
    echo "Generated $output_path"
  done
done

UI_FONT_SIZES=(10 12)
UI_FONT_STYLES=("Regular" "Bold")

# Arabic glyphs for UI text (menus, file browser titles). The built-in fonts
# must cover the *output* of MiniBidi's do_shape() — contextual presentation
# forms — not base letters, or shaped UI text silently drops glyphs.
# Curated for firmware-size budget: core Arabic (Presentation Forms-B,
# incl. the Lam-Alef ligature forms) plus the Farsi/Urdu extra letters'
# Presentation Forms-A blocks, the few characters shaping leaves at their
# base codepoint, Arabic punctuation, and both digit sets. No harakat and
# no Sindhi/Pashto/Kurdish forms — book text gets those from SD-card fonts.
ARABIC_INTERVALS=(
  --additional-intervals 0x060C,0x060C  # Arabic comma
  --additional-intervals 0x061B,0x061B  # Arabic semicolon
  --additional-intervals 0x061F,0x061F  # Arabic question mark
  --additional-intervals 0x0621,0x0621  # hamza (non-joining, never shaped)
  --additional-intervals 0x0640,0x0640  # tatweel
  --additional-intervals 0x0654,0x0654  # Persian/Urdu ezafe hamza, Arabic hamza carriers
  --additional-intervals 0x0660,0x0669  # Arabic-Indic digits
  --additional-intervals 0x06BA,0x06BA  # noon ghunna base (initial/medial keep base cp)
  --additional-intervals 0x06D4,0x06D4  # Urdu full stop
  --additional-intervals 0x06D5,0x06D5  # ae (isolated; Kurdish/Uyghur/Ottoman) — has no presentation form
  --additional-intervals 0x06F0,0x06F9  # extended Arabic-Indic digits (Farsi/Urdu)
  --additional-intervals 0xFB56,0xFB59  # peh (Farsi)
  --additional-intervals 0xFB66,0xFB69  # tteh (Urdu)
  --additional-intervals 0xFB7A,0xFB7D  # tcheh (Farsi)
  --additional-intervals 0xFB88,0xFB95  # ddal, jeh, rreh (Urdu), keheh, gaf (Farsi/Urdu)
  --additional-intervals 0xFB9E,0xFB9F  # noon ghunna isolated/final (Urdu)
  --additional-intervals 0xFBA6,0xFBB1  # heh goal, heh doachashmee, yeh barree(+hamza) (Urdu)
  --additional-intervals 0xFBFC,0xFBFF  # farsi yeh (Farsi/Urdu)
  --additional-intervals 0xFE80,0xFEFC  # Presentation Forms-B: core Arabic + Lam-Alef
)

for size in ${UI_FONT_SIZES[@]}; do
  for style in ${UI_FONT_STYLES[@]}; do
    font_name="ubuntu_${size}_$(echo $style | tr '[:upper:]' '[:lower:]')"
    # UI text is heavy (SemiBold = 650, ExtraBold = 800, cut from the variable
    # fonts) so its strokes stay solid at the 1-bit cutoff in fontconvert.py.
    # The Noto fallbacks use the same weights so Hebrew, Arabic and other
    # scripts match the Latin text.
    ui_style=$([ "$style" = "Bold" ] && echo ExtraBold || echo SemiBold)
    font_path="../builtinFonts/source/Ubuntu/UbuntuSans-${ui_style}.ttf"
    latin_fallback_path="../builtinFonts/source/NotoSans/NotoSans-${ui_style}.ttf"
    hebrew_path="../builtinFonts/source/NotoSansHebrew/NotoSansHebrew-${ui_style}.ttf"
    arabic_path="../builtinFonts/source/NotoSansArabic/NotoSansArabic-${ui_style}.ttf"
    # Ubuntu lacks the Latin Extended Additional block (U+1EA0-U+1EF9) used for
    # Vietnamese tone marks. Append a Vietnamese-only Ubuntu cut so those glyphs
    # are filled from it while every glyph Ubuntu already has stays unchanged
    # (fontstack is ordered by descending priority).
    viet_path="../builtinFonts/source/Ubuntu/Ubuntu-Vietnamese-${style}.ttf"
    output_path="../builtinFonts/${font_name}.h"
    python fontconvert.py $font_name $size $font_path $latin_fallback_path $hebrew_path $arabic_path $viet_path \
      --additional-intervals 0x05D0,0x05EA "${ARABIC_INTERVALS[@]}" --force-autohint > $output_path
    echo "Generated $output_path"
  done
done

# The small UI face is Ubuntu Sans SemiBold too, so UI text stays in one family.
# At this size the stem of "1" sits across a pixel boundary and comes out 3 px
# wide next to the 2 px strokes of the other digits; a quarter-pixel nudge
# lands it on two pixels.
python fontconvert.py ubuntu_8_regular 8 \
  ../builtinFonts/source/Ubuntu/UbuntuSans-SemiBold.ttf \
  ../builtinFonts/source/NotoSans/NotoSans-SemiBold.ttf \
  ../builtinFonts/source/NotoSansHebrew/NotoSansHebrew-SemiBold.ttf \
  ../builtinFonts/source/NotoSansArabic/NotoSansArabic-SemiBold.ttf \
  ../builtinFonts/source/Ubuntu/Ubuntu-Vietnamese-Regular.ttf \
  --additional-intervals 0x05D0,0x05EA "${ARABIC_INTERVALS[@]}" \
  --glyph-x-nudge 0x31,16 --force-autohint > ../builtinFonts/ubuntu_8_regular.h

# Small-panel UI faces, bound under the UI_10/UI_12/SMALL ids on those boards
# (see main.cpp): 7 pt for UI_10, 8 pt for UI_12 (ubuntu_8_regular above, plus
# a bold cut), 6 pt for SMALL. Same font stack and flags as the 10/12 pt faces.
small_ui_face() {
  local font_name=$1 size=$2 style=$3
  local ui_style=$([ "$style" = "Bold" ] && echo ExtraBold || echo SemiBold)
  python fontconvert.py $font_name $size \
    ../builtinFonts/source/Ubuntu/UbuntuSans-${ui_style}.ttf \
    ../builtinFonts/source/NotoSans/NotoSans-${ui_style}.ttf \
    ../builtinFonts/source/NotoSansHebrew/NotoSansHebrew-${ui_style}.ttf \
    ../builtinFonts/source/NotoSansArabic/NotoSansArabic-${ui_style}.ttf \
    ../builtinFonts/source/Ubuntu/Ubuntu-Vietnamese-${style}.ttf \
    --additional-intervals 0x05D0,0x05EA "${ARABIC_INTERVALS[@]}" --force-autohint > ../builtinFonts/${font_name}.h
  echo "Generated ../builtinFonts/${font_name}.h"
}
small_ui_face ubuntu_6_regular 6 Regular
small_ui_face ubuntu_7_regular 7 Regular
small_ui_face ubuntu_7_bold 7 Bold
small_ui_face ubuntu_8_bold 8 Bold

# Murphy M3 and T-Deck Pro UI faces (the owner's look), bound under UI_10 (7 pt) and UI_12 (8 pt):
# the classic Ubuntu Regular and Bold its earlier firmware used, with stroke edges
# kept (--bw-threshold 2, that firmware's 1-bit cutoff).
murphy_ui_face() {
  local font_name=$1 size=$2 style=$3
  python fontconvert.py $font_name $size \
    ../builtinFonts/source/Ubuntu/Ubuntu-${style}.ttf \
    ../builtinFonts/source/NotoSans/NotoSans-${style}.ttf \
    ../builtinFonts/source/NotoSansHebrew/NotoSansHebrew-${style}.ttf \
    ../builtinFonts/source/NotoSansArabic/NotoSansArabic-${style}.ttf \
    ../builtinFonts/source/Ubuntu/Ubuntu-Vietnamese-${style}.ttf \
    --additional-intervals 0x05D0,0x05EA "${ARABIC_INTERVALS[@]}" --bw-threshold 2 > ../builtinFonts/${font_name}.h
  echo "Generated ../builtinFonts/${font_name}.h"
}
murphy_ui_face murphy_ui_7_regular 7 Regular
murphy_ui_face murphy_ui_7_bold 7 Bold
murphy_ui_face murphy_ui_8_regular 8 Regular
murphy_ui_face murphy_ui_8_bold 8 Bold
# The same faces for the owner's look on the LilyGo T5 S3 (about 234 PPI), bound
# under UI_10 (12 pt) and UI_12 (14 pt) there: about the Murphy's size in millimeters.
murphy_ui_face owner_ui_12_regular 12 Regular
murphy_ui_face owner_ui_12_bold 12 Bold
murphy_ui_face owner_ui_14_regular 14 Regular
murphy_ui_face owner_ui_14_bold 14 Bold

echo ""
echo "Running compression verification..."
python verify_compression.py ../builtinFonts/
