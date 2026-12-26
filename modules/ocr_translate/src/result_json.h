// Purpose: Build UTF-8 job results without per-block WinRT objects
// Entry: ResultJson
// Layer: L4 ocr_translate
// Thread: Worker-Pool
// Ownership: one buffer per job, no shared mutable state
// License: GPL-3.0
#pragma once
#include "translate.h"
#include <charconv>
#include <cmath>
#include <string_view>

namespace coop::ocr_translate {
class ResultJson {
    std::string data{"{"};

    static void quote(std::string &out, std::string_view value) {
        constexpr char hex[] = "0123456789abcdef";
        out += '"';
        for (unsigned char c : value) {
            if (c == '\n') out += "\\n";
            else if (c == '\r') out += "\\r";
            else if (c == '\t') out += "\\t";
            else if (c < 0x20) {
                out += "\\u00";
                out += hex[c >> 4];
                out += hex[c & 15];
            } else {
                if (c == '"' || c == '\\') out += '\\';
                out += static_cast<char>(c);
            }
        }
        out += '"';
    }

    static void numeric(std::string &out, auto value) {
        char buffer[64];
        auto [end, ec] = std::to_chars(buffer, buffer + sizeof(buffer), value);
        if (ec != std::errc{}) throw std::runtime_error("result_number");
        out.append(buffer, end);
    }

    void field(std::string_view key) {
        if (data.size() > 1) data += ',';
        quote(data, key);
        data += ':';
    }

  public:
    ResultJson() { data.reserve(4096); }
    void put(std::string_view key, std::string_view value) {
        field(key);
        quote(data, value);
    }
    void number(std::string_view key, int value) {
        field(key);
        numeric(data, value);
    }
    void blocks(const std::vector<OcrResult> &items) {
        data.reserve(data.size() + 96 * items.size());
        field("blocks");
        data += '[';
        bool first = true;
        for (const auto &block : items) {
            if (!first) data += ',';
            first = false;
            data += R"({"text":)";
            quote(data, block.text);
            data += R"(,"x":)";
            numeric(data, block.box.x);
            data += R"(,"y":)";
            numeric(data, block.box.y);
            data += R"(,"width":)";
            numeric(data, block.box.width);
            data += R"(,"height":)";
            numeric(data, block.box.height);
            data += R"(,"confidence":)";
            numeric(data, std::isfinite(block.confidence) ? block.confidence : 0.f);
            data += '}';
        }
        data += ']';
    }
    void translations(const std::vector<Translation> &items) {
        field("translations");
        data += '[';
        for (size_t i = 0; i < items.size(); ++i) {
            if (i) data += ',';
            data += R"({"engine":)";
            quote(data, items[i].engine);
            data += R"(,"error":)";
            quote(data, items[i].error);
            data += R"(,"lines":[)";
            for (size_t j = 0; j < items[i].lines.size(); ++j) {
                if (j) data += ',';
                quote(data, items[i].lines[j]);
            }
            data += "]}";
        }
        data += ']';
    }
    std::string_view finish() {
        data += '}';
        return data;
    }
};
} // namespace coop::ocr_translate
