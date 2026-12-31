// Purpose: extract display data without changing clipboard payloads
// Entry: summarizeText, summarizeFiles
// Layer: L4
// Thread: history and reply workers, no shared parser state
// Ownership: results own all strings
// License: GPL-3.0
#pragma once
#include <string>
#include <string_view>
#include <vector>
#include <cstdint>

namespace coop::clipboard_input {
constexpr size_t summaryWindow = 65536;
struct TextSummary {
    std::string text;
    bool truncated{};
};
struct FileSummary {
    std::string firstFileName, parentDir;
    uint32_t fileCount{};
    std::vector<std::string> paths;
};
TextSummary summarizeText(std::string_view kind, std::string_view bytes, size_t originalSize);
FileSummary summarizeFiles(std::string_view bytes, uint32_t validatedCount = 0);
std::string filePreview(std::string_view name);
std::string listPreview(std::string_view text);
}
