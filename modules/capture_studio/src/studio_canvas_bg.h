// Purpose: Import and prepare custom canvas backgrounds
// Entry: chooseCanvasImage, pasteCanvasImage, canvasBackground
// Layer: L4 capture_studio
// Thread: UI for dialog and clipboard, shared preview and export cache
// Ownership: Immutable shared images and rendered pixels
// License: GPL-3.0
#pragma once
#include <windows.h>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace coop::capture_studio {
struct CustomCanvasImage {
    int width = 0, height = 0;
    std::vector<uint32_t> pixels, thumbnail; // Straight AARRGGBB, 64x64 circular thumbnail
    uint64_t id = 0;
};
using CanvasImage = std::shared_ptr<const CustomCanvasImage>;

CanvasImage chooseCanvasImage(HWND owner, bool& cancelled);
CanvasImage pasteCanvasImage(HWND owner);
CanvasImage loadCanvasImage(const std::wstring& path);
CanvasImage decodeCanvasDib(std::span<const uint8_t> bytes);
CanvasImage decodeCanvasPng(std::span<const uint8_t> bytes);
std::shared_ptr<const std::vector<uint32_t>> canvasBackground(
    const CanvasImage& image, int w, int h, float blur);
}
