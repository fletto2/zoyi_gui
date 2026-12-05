#pragma once

// The IBM Plex faces built into the app (ui/fontdata.cpp, tools/embed_fonts.py),
// so the look doesn't depend on the fonts a system has.
namespace theme {

struct EmbeddedFont {
    const char *name;
    const unsigned char *data;
    unsigned long size;
};
extern const EmbeddedFont kEmbeddedFonts[];
extern const int kEmbeddedFontCount;

} // namespace theme
