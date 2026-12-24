#pragma once

// Small panels (CROSSPOINT_SMALL_PANEL: Murphy M3, LilyGo T-Deck Pro) build the
// 5-10 pt reader cuts and the 6/7/8 pt UI faces in place of 12-18 pt and 10/12 pt.
#if CROSSPOINT_SMALL_PANEL
#include <builtinFonts/notosans_5_bold.h>
#include <builtinFonts/notosans_5_bolditalic.h>
#include <builtinFonts/notosans_5_italic.h>
#include <builtinFonts/notosans_5_regular.h>
#include <builtinFonts/notosans_6_bold.h>
#include <builtinFonts/notosans_6_bolditalic.h>
#include <builtinFonts/notosans_6_italic.h>
#include <builtinFonts/notosans_6_regular.h>
#include <builtinFonts/notosans_7_bold.h>
#include <builtinFonts/notosans_7_bolditalic.h>
#include <builtinFonts/notosans_7_italic.h>
#include <builtinFonts/notosans_7_regular.h>
#include <builtinFonts/notosans_8_bold.h>
#include <builtinFonts/notosans_8_bolditalic.h>
#include <builtinFonts/notosans_8_italic.h>
#include <builtinFonts/notosans_8_regular.h>
#include <builtinFonts/notosans_9_bold.h>
#include <builtinFonts/notosans_9_bolditalic.h>
#include <builtinFonts/notosans_9_italic.h>
#include <builtinFonts/notosans_9_regular.h>
#include <builtinFonts/notosans_10_bold.h>
#include <builtinFonts/notosans_10_bolditalic.h>
#include <builtinFonts/notosans_10_italic.h>
#include <builtinFonts/notosans_10_regular.h>
#include <builtinFonts/ubuntu_6_regular.h>
#include <builtinFonts/ubuntu_7_bold.h>
#include <builtinFonts/ubuntu_7_regular.h>
#include <builtinFonts/ubuntu_8_bold.h>
#include <builtinFonts/ubuntu_8_regular.h>
#if CROSSPOINT_OWNER_LOOK
// The owner's look: classic Ubuntu UI faces, as the earlier Murphy firmware had them.
#include <builtinFonts/murphy_ui_7_bold.h>
#include <builtinFonts/murphy_ui_7_regular.h>
#include <builtinFonts/murphy_ui_8_bold.h>
#include <builtinFonts/murphy_ui_8_regular.h>
#endif
#else
#include <builtinFonts/notosans_12_bold.h>
#include <builtinFonts/notosans_12_bolditalic.h>
#include <builtinFonts/notosans_12_italic.h>
#include <builtinFonts/notosans_12_regular.h>
#include <builtinFonts/notosans_14_bold.h>
#include <builtinFonts/notosans_14_bolditalic.h>
#include <builtinFonts/notosans_14_italic.h>
#include <builtinFonts/notosans_14_regular.h>
#include <builtinFonts/notosans_16_bold.h>
#include <builtinFonts/notosans_16_bolditalic.h>
#include <builtinFonts/notosans_16_italic.h>
#include <builtinFonts/notosans_16_regular.h>
#include <builtinFonts/notosans_18_bold.h>
#include <builtinFonts/notosans_18_bolditalic.h>
#include <builtinFonts/notosans_18_italic.h>
#include <builtinFonts/notosans_18_regular.h>
#include <builtinFonts/ubuntu_10_bold.h>
#include <builtinFonts/ubuntu_10_regular.h>
#include <builtinFonts/ubuntu_12_bold.h>
#include <builtinFonts/ubuntu_12_regular.h>
#include <builtinFonts/ubuntu_8_regular.h>
#if CROSSPOINT_OWNER_LOOK
// The owner's look on the LilyGo T5 S3 (about 234 PPI): the Murphy's classic Ubuntu
// UI faces at the sizes that read about as large there.
#include <builtinFonts/owner_ui_12_bold.h>
#include <builtinFonts/owner_ui_12_regular.h>
#include <builtinFonts/owner_ui_14_bold.h>
#include <builtinFonts/owner_ui_14_regular.h>
#endif
#endif
