// Purpose: Image and text values shared by OCR, layout and translation
// Entry: recognize, paint
// Layer: L4 ocr_translate
// Thread: Worker-Pool
// Ownership: request-scoped values and RAII resources
// License: GPL-3.0
#pragma once
#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

namespace coop::ocr_translate {
namespace fs = std::filesystem;
struct Rect {
    int x{}, y{}, width{}, height{};
};
struct OcrResult {
    std::string text;
    Rect box;
    std::vector<Rect> charBoxes{};
    float confidence{1};
    bool startsRow{true};
};
OcrResult decodeCtc(Rect, const std::vector<float>&, const std::vector<std::string>&, int, int, bool);
struct Page {
    std::vector<OcrResult> blocks;
    std::string backend, fallback;
};
struct Image {
    int width, height;
    std::vector<uint8_t> bgra;
    uint8_t *pixel(int x, int y) { return bgra.data() + 4 * (y * width + x); }
    const uint8_t *pixel(int x, int y) const { return bgra.data() + 4 * (y * width + x); }
};
struct Options {
    fs::path models;
    std::string language{"auto"}, engine{"auto"}, tier{"small"};
    std::stop_token stop{};
};
inline void check(std::stop_token stop) {
    if (stop.stop_requested())
        throw std::runtime_error("cancelled");
}
struct MissingLanguage : std::runtime_error {
    MissingLanguage()
        : std::runtime_error(
              "Install the Windows OCR language pack in Language & region. 请在语言和区域中安装 OCR 语言包。") {
    }
};
enum class PrewarmState {
    Idle,
    Running,
    Ready,
    FallbackWindows,
};
struct PrewarmSnapshot {
    PrewarmState state{PrewarmState::Idle};
    std::string backend;
    fs::path modelsDir;
};
using ConsentPrompt = bool (*)(std::wstring_view title, std::wstring_view body,
                               std::wstring_view confirmLabel) noexcept;
fs::path resolveModelsDir(const fs::path &exeDir, const fs::path &sharedData);
void startPrewarm(const fs::path &modelsDir, bool preferGpu = true) noexcept;
PrewarmSnapshot prewarmSnapshot() noexcept;
PrewarmSnapshot waitPrewarm(uint32_t timeoutMs = 15000) noexcept;
void releasePrewarm() noexcept;
void setConsentPromptForTest(ConsentPrompt prompt) noexcept;
Image loadImage(const fs::path &);
Image captureRegion(Rect);
bool nonBlackFrame(const Image &);
std::vector<uint8_t> encodePng(const Image &);
void saveImage(const fs::path &, const Image &);
Page recognize(const Image &, const Options &);
Page nativeOcr(const Image &, const Options &);
Image paint(const Image &, const std::vector<OcrResult> &, const std::vector<std::string> &,
            std::string_view target = {});
} // namespace coop::ocr_translate
