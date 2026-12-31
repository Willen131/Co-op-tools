// Purpose: Publish one table as Excel HTML and Unicode Markdown or TSV
// Entry: OcrTableGrid::copyToClipboard
// Layer: L4 ocr_translate
// Thread: Worker-Pool
// Ownership: Global memory transfers to Windows on successful SetClipboardData
// License: GPL-3.0
#include "clipboard.h"
#include <coop/foundation.h>
#include <winrt/base.h>
#include <memory>

namespace coop::ocr_translate {
std::string OcrTableGrid::toCfHtml() const {
    if (!isTable || cells.empty() || !colCount)
        return {};
    std::string html = "Version:1.0\r\nStartHTML:0000000000\r\nEndHTML:0000000000\r\n"
                       "StartFragment:0000000000\r\nEndFragment:0000000000\r\n";
    const auto start = html.size();
    html += "<html><head><meta charset=\"utf-8\"></head><body><!--StartFragment-->";
    const auto fragment = html.size();
    html += "<table>";
    for (auto &row : cells) {
        html += "<tr>";
        for (size_t i = 0; i < colCount; ++i) {
            html += "<td>";
            if (i < row.size())
                for (char c : row[i]) {
                    switch (c) {
                    case '&': html += "&amp;"; break;
                    case '<': html += "&lt;"; break;
                    case '>': html += "&gt;"; break;
                    case '"': html += "&quot;"; break;
                    case '\r': break;
                    case '\n': html += "<br>"; break;
                    default: html += c;
                    }
                }
            html += "</td>";
        }
        html += "</tr>";
    }
    html += "</table>";
    const auto end = html.size();
    html += "<!--EndFragment--></body></html>";
    auto offset = [&](std::string_view key, size_t value) {
        auto digits = std::to_string(value);
        if (digits.size() > 10)
            throw std::length_error("clipboard_payload");
        html.replace(html.find(key) + key.size() + 10 - digits.size(), digits.size(), digits);
    };
    offset("StartHTML:", start);
    offset("EndHTML:", html.size());
    offset("StartFragment:", fragment);
    offset("EndFragment:", end);
    return html;
}

void OcrTableGrid::copyToClipboard(bool markdown) const {
    publishTable(*this, markdown, {});
}

void publishTable(const OcrTableGrid &table, bool markdown, const ClipboardApi &api) {
    const auto html = table.toCfHtml();
    const auto plain = winrt::to_hstring(markdown ? table.toMarkdown() : table.toTsv());
    const UINT format = RegisterClipboardFormatW(L"HTML Format");
    if (!format || html.empty())
        throw std::runtime_error("clipboard_format");
    auto allocate = [](const void *source, size_t bytes) {
        std::unique_ptr<void, decltype(&GlobalFree)> memory(GlobalAlloc(GMEM_MOVEABLE, bytes), GlobalFree);
        auto dest = memory ? GlobalLock(memory.get()) : nullptr;
        if (!dest)
            throw std::bad_alloc();
        std::memcpy(dest, source, bytes);
        GlobalUnlock(memory.get());
        return memory;
    };
    auto rich = allocate(html.c_str(), html.size() + 1);
    auto text = allocate(plain.c_str(), (plain.size() + 1ull) * sizeof(wchar_t));
    std::unique_ptr<HWND__, decltype(&DestroyWindow)> owner(
        CreateWindowExW(0, L"STATIC", nullptr, 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr),
        DestroyWindow);
    std::unique_lock clipLock(foundation::process_clipboard_mutex(), std::try_to_lock);
    if (!clipLock || !owner || !api.open(owner.get()))
        throw std::runtime_error("clipboard_busy");
    struct Close {
        const ClipboardApi &api;
        ~Close() { api.close(); }
    } close{api};
    if (!api.empty() || !api.set(format, rich.get()))
        throw std::runtime_error("clipboard_html");
    rich.release();
    if (!api.set(CF_UNICODETEXT, text.get())) {
        api.empty();
        throw std::runtime_error("clipboard_text");
    }
    text.release();
}
} // namespace coop::ocr_translate
