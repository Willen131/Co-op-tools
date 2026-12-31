// Purpose: Selection-only OCR hint for glyph matching
// Entry: readOriginal
// Layer: L4 capture_snip
// Thread: UI and Windows OCR callback
// Ownership: session-local resources
// License: GPL-3.0
#pragma once
#include "Image.h"
#include <memory>
#include <string>
namespace coop::capture_snip {
constexpr UINT glyphReady = WM_APP + 74;
struct GlyphSource;
std::shared_ptr<GlyphSource> readOriginal(HWND, const Image &, RECT) noexcept;
std::wstring glyphText(const std::shared_ptr<GlyphSource> &);
}
