// Purpose: Grid and UTF-8 table formats
// Entry: OcrTableGrid
// Layer: L4 ocr_translate
// Thread: Worker-Pool
// Ownership: request-scoped values and RAII resources
// License: GPL-3.0
#pragma once
#include "core.h"
namespace coop::ocr_translate {
namespace OcrTableConstants {
inline constexpr size_t kMinTableRows = 2, kMinTableCols = 2, kMinMultiColRows = 2;
}
void orderBlocks(std::vector<OcrResult> &blocks, bool rightToLeft);
bool continuesParagraph(const OcrResult &, const OcrResult &);
std::string formatPage(const std::vector<OcrResult> &, std::string_view mode, bool table);
struct OcrTableGrid {
    bool isTable{};
    size_t rowCount{}, colCount{};
    std::vector<std::vector<std::string>> cells;
    std::string toTsv(const char *lineEnding = "\r\n") const;
    std::string toMarkdown() const;
    std::string toCsv(bool withUtf8Bom = true) const;
    std::string toCfHtml() const;
    void copyToClipboard(bool markdown) const;
};
struct OcrTableReconstructor {
    static OcrTableGrid reconstruct(const std::vector<OcrResult> &);
    static bool hasTableStructure(const std::vector<OcrResult> &);
};
} // namespace coop::ocr_translate
