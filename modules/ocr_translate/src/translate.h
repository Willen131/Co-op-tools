// Purpose: Translation routing and injectable HTTPS boundary
// Entry: compare
// Layer: L4 ocr_translate
// Thread: Worker-Pool
// Ownership: request-scoped values and RAII resources
// License: GPL-3.0
#pragma once
#include "core.h"
#include <functional>
#include <map>

namespace coop::ocr_translate {
using Lines = std::vector<std::string>;
struct Translation {
    std::string engine;
    Lines lines;
    std::string error;
};
struct Plan {
    Lines engines;
    std::string source{"auto"}, target{"zh-CN"};
    bool online{};
    std::map<std::string, std::string> glossary;
    std::stop_token stop;
    fs::path dataRoot{};
    std::string endpoint{"https://api.openai.com/v1"}, model{"gpt-4o-mini"};
    bool overlay{};
};
bool validEngine(std::string_view engine) noexcept;
void clearTranslationCache() noexcept;
void validateOpenAI(const Plan &);
using Transport = std::function<std::string(const std::string &, const std::string &, const std::string &)>;
fs::path resolveSharedDataRoot();
bool isPureOfflineLocked(const fs::path &dataRoot = {}) noexcept;
std::vector<Translation> compare(const Lines &, const Plan &, Transport transport = {});
} // namespace coop::ocr_translate
