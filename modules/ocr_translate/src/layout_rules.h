// Purpose: Identify OCR spans that must survive image translation unchanged
// Entry: protectedText
// Layer: L4 ocr_translate
// Thread: Worker-Pool
// Ownership: read-only UTF-8 views
// License: GPL-3.0
#pragma once
#include <algorithm>
#include <string>
#include <string_view>

namespace coop::ocr_translate {
inline bool protectedText(std::string_view s) {
    constexpr auto space = " \t\n\r";
    auto start = s.find_first_not_of(space);
    if (start == s.npos) return true;
    s = s.substr(start, s.find_last_not_of(space) - start + 1);
    auto contains = [&](std::string_view part) { return s.find(part) != s.npos; };
    if (contains(":/") || contains("\\") || s.starts_with("/") || s.starts_with("~/") ||
        s.starts_with("./") || s.starts_with("../") || contains("::") || contains("->") ||
        contains("=>") || contains("==") || contains("!=") || contains("++") || contains("&&") ||
        contains("||") || (s.starts_with('{') && s.ends_with('}')) ||
        (s.starts_with('[') && s.ends_with(']')))
        return true;
    if (auto colon = s.find(':'); colon != s.npos) {
        auto key = s.substr(0, colon);
        if (key.find_last_of("\"'") != key.npos) return true;
        auto value = s.substr(colon + 1);
        auto first = value.find_first_not_of(space);
        if (first != value.npos && (std::string_view("\"'[{").find(value[first]) != s.npos ||
            value.substr(first) == "true" || value.substr(first) == "false" ||
            value.substr(first) == "null")) return true;
    }
    auto digit = [](char c) { return c >= '0' && c <= '9'; };
    auto lower = [](char c) { return c >= 'a' && c <= 'z'; };
    auto upper = [](char c) { return c >= 'A' && c <= 'Z'; };
    if (s.find_first_not_of("0123456789# .,:;+-/%()[]_") == s.npos) return true;
    auto hash = s.substr(s.starts_with('#') ? 1 : 0);
    if (hash.size() >= 7 && hash.size() <= 64 &&
        hash.find_first_not_of("0123456789abcdefABCDEF") == hash.npos) return true;
    std::string folded(s);
    for (auto &c : folded) {
        if (upper(c)) c = static_cast<char>(c - 'A' + 'a');
        else if (c == '\t' || c == '\r' || c == '\n') c = ' ';
    }
    if (folded.starts_with("www.") || folded.starts_with("mailto:")) return true;
    for (auto prefix : {"select ", "insert ", "update ", "delete ", "create ", "drop ", "alter ",
                        "where ", "from ", "join ", "order by ", "group by ", "with "}) {
        if (!folded.starts_with(prefix)) continue;
        if (contains("=") || contains("*") || contains(";") || folded.find(" from ") != s.npos ||
            folded.find(" into ") != s.npos || folded.find(" table ") != s.npos ||
            folded.find(" set ") != s.npos || folded.find(" as ") != s.npos ||
            folded.starts_with("select ")) return true;
    }
    if (contains(" = ") || contains("();") || contains(");") || s.starts_with("#include ") ||
        (contains("=") && (s.ends_with(';') || s.starts_with("let ") || s.starts_with("var ") ||
                           s.starts_with("const ") || s.starts_with("auto ")))) return true;
    if (s.find_first_of(space) != s.npos) return false;
    if (contains("_") || contains("/") || contains("=") || contains("@") ||
        (contains("(") && contains(")"))) return true;
    bool numbered = false;
    for (size_t i = 0; i < s.size(); ++i) {
        if (digit(s[i])) numbered = true;
        if (i && lower(s[i - 1]) && upper(s[i])) return true;
        if (i && s[i] == '.' && i + 1 < s.size() && (lower(s[i + 1]) || upper(s[i + 1]))) return true;
    }
    return numbered && s.find_first_not_of("0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ.-#") == s.npos;
}
} // namespace coop::ocr_translate
