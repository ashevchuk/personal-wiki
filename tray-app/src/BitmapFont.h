#pragma once

#include <raylib.h>

#include <string>
#include <vector>

namespace wikitray {

// Loads the embedded bitmap strike (EBLC/EBDT, 1 bit per pixel) of a
// TrueType font at `ppem`, the glyphs a terminal shows when it renders
// the font without antialiasing. raylib only rasterizes outlines, which
// for a bitmap design such as Terminus do not reproduce the hand-drawn
// pixels. Returns a Font whose texture id is 0 if the file or the strike
// cannot be read. Codepoints the font lacks are left out.
Font loadBitmapStrikeFont(const std::string& path, int ppem, const std::vector<int>& codepoints);

}  // namespace wikitray
