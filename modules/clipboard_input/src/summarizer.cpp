// Purpose: bounded CF_HTML, RTF and DROPFILES display extraction
// Entry: summarizeText, summarizeFiles, listPreview
// Layer: L4
// Thread: worker-local, no clipboard, shell or file access
// Ownership: all offsets refer to one bounded source window
// License: GPL-3.0
#include "summarizer.h"
#include "core.h"
#include <shlobj.h>
#include <array>
#include <charconv>
#include <cstring>

namespace coop::clipboard_input {
namespace {
using View = std::string_view;
bool letter(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
bool digit(char c) { return c >= '0' && c <= '9'; }
bool oneOf(View value, std::initializer_list<View> choices) {
    return std::find(choices.begin(), choices.end(), value) != choices.end();
}
template<typename T> bool number(View s, T& out, int base = 10) {
    if (s.empty()) return false;
    const auto end = s.data() + s.size();
    const auto parsed = std::from_chars(s.data(), end, out, base);
    return parsed.ec == std::errc{} && parsed.ptr == end;
}
void appendEntity(std::wstring& out, View name) {
    if (name == "nbsp") out += L' ';
    else if (name == "amp") out += L'&';
    else if (name == "lt") out += L'<';
    else if (name == "gt") out += L'>';
    else if (name == "quot") out += L'"';
    else if (name == "apos") out += L'\'';
    else if (name.starts_with('#')) {
        const bool hex = name.starts_with("#x") || name.starts_with("#X");
        uint32_t cp{};
        if (!number(name.substr(hex ? 2 : 1), cp, hex ? 16 : 10) || !cp ||
            cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff)) cp = 0xfffd;
        if (cp > 0xffff) {
            cp -= 0x10000;
            out += static_cast<wchar_t>(0xd800 + (cp >> 10));
            cp = 0xdc00 + (cp & 1023);
        }
        out += static_cast<wchar_t>(cp);
    } else {
        out += L'&';
        out += detail::utf8ToUtf16(name);
        out += L';';
    }
}
void htmlData(std::wstring& out, View s) {
    while (!s.empty()) {
        const auto pos = s.find('&');
        out += detail::utf8ToUtf16(s.substr(0, pos));
        if (pos == s.npos) break;
        s.remove_prefix(pos + 1);
        const auto end = s.substr(0, 32).find_first_of(";& \r\n\t");
        if (end == s.npos || s[end] != ';') { out += L'&'; continue; }
        appendEntity(out, s.substr(0, end));
        s.remove_prefix(end + 1);
    }
}
struct HtmlRange {
    size_t context{}, first{}, last{};
};
HtmlRange htmlRange(View s, View lower, size_t total, bool& cut) {
    size_t header = s.starts_with("\xef\xbb\xbf") ? 3 : 0;
    size_t begin = s.npos, end = s.npos, first = s.npos, last = s.npos;
    while (header < s.size()) {
        const auto lineEnd = lower.find_first_of("\r\n<", header);
        auto line = lower.substr(header, lineEnd - header);
        const auto colon = line.find(':');
        if (colon == line.npos) break;
        const auto key = line.substr(0, colon);
        if (!oneOf(key, {"version","starthtml","endhtml","startfragment","endfragment",
                         "startselection","endselection","sourceurl"})) break;
        auto value = line.substr(colon + 1);
        while (!value.empty() && value.front() == ' ') value.remove_prefix(1);
        size_t offset{};
        if (number(value, offset)) {
            if (key == "starthtml") begin = offset;
            if (key == "endhtml") end = offset;
            if (key == "startfragment") first = offset;
            if (key == "endfragment") last = offset;
        }
        if (lineEnd == s.npos) { header = s.size(); break; }
        header = lineEnd;
        while (header < s.size() && (s[header] == '\r' || s[header] == '\n')) ++header;
    }
    auto boundary = [&](size_t i) { return i >= s.size() || (s[i] & 0xc0) != 0x80; };
    if (begin < header || begin >= end || end > total || !boundary(begin) || !boundary(end)) {
        begin = header;
        end = total;
    }
    if (first < begin || first > last || last > end || !boundary(first) || !boundary(last)) {
        first = begin;
        last = end;
        constexpr View marker = "<!--startfragment-->";
        if (const auto a = lower.find(marker, begin); a < end) {
            const auto b = lower.find("<!--endfragment-->", a + marker.size());
            if (b <= end) { first = a + marker.size(); last = b; }
        }
    }
    cut = last > s.size();
    return {begin, first, std::min(last, s.size())};
}
std::wstring htmlText(View s, size_t total, bool& cut) {
    // Do not display replacement characters for a scalar split by the scan boundary.
    if (total > s.size() && !s.empty()) {
        auto start = s.size() - 1;
        while (start && (s[start] & 0xc0) == 0x80) --start;
        const auto lead = static_cast<unsigned char>(s[start]);
        const size_t expected = lead >= 0xf0 ? 4 : lead >= 0xe0 ? 3 : lead >= 0xc0 ? 2 : 1;
        if (s.size() - start < expected) s = s.substr(0, start);
    }
    if (auto zero = s.find('\0'); zero != s.npos) { s = s.substr(0, zero); total = zero; }
    std::string lower(s);
    for (auto& c : lower) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 'a' - 'A');
    const auto range = htmlRange(s, lower, total, cut);
    s = s.substr(0, range.last);
    std::wstring out;
    bool head = false;
    View raw;
    size_t i = range.context;
    while (i < s.size()) {
        if (!raw.empty()) {
            // Only the matching end tag has syntax inside script or style.
            const auto next = lower.find(raw == "script" ? "</script" : "</style", i);
            if (next >= s.size()) return out;
            i = next;
            const auto after = i + 2 + raw.size();
            if (after >= s.size()) return out;
            if (View(" \t\r\n\f/>").find(s[after]) == s.npos) { i = after; continue; }
            raw = {};
        }
        if (s[i] != '<') {
            const auto finish = std::min(s.find('<', i), s.size());
            const auto start = std::max(i, range.first);
            if (!head && start < finish) htmlData(out, s.substr(start, finish - start));
            i = finish;
            continue;
        }
        const auto tag = i++;
        if (s.substr(tag).starts_with("<!--")) {
            const auto end = s.find("-->", i + 3);
            if (end == s.npos) break;
            i = end + 3;
            continue;
        }
        const bool closing = i < s.size() && s[i] == '/';
        if (closing) ++i;
        if (i == s.size()) break;
        if (!letter(s[i]) && s[i] != '!' && s[i] != '?') {
            if (!head && tag >= range.first) out += L'<';
            i = tag + 1;
            continue;
        }
        const auto start = i;
        while (i < s.size() && View(" \t\r\n\f/>").find(s[i]) == s.npos) ++i;
        const auto name = View(lower).substr(start, i - start);
        char quote{};
        while (i < s.size()) {
            const auto c = s[i++];
            if (quote) { if (c == quote) quote = 0; }
            else if (c == '\'' || c == '"') quote = c;
            else if (c == '>') break;
        }
        if (!closing && (name == "style" || name == "script")) raw = name;
        else if (name == "head") head = !closing;
        else if (!head && tag >= range.first) {
            if (oneOf(name, {"br","p","div","li","tr","hr","h1","h2","h3","h4","h5","h6"})) out += L'\n';
            else if (name == "td" || name == "th") out += L' ';
        }
    }
    return out;
}

struct Group {
    UINT codePage = 1252;
    int uc = 1;
    bool skip{};
};
std::wstring rtfText(View s, bool& cut) {
    std::array<Group, 128> stack{};
    std::wstring out;
    std::string ansi;
    Group group;
    size_t depth{};
    int fallback{};
    auto flush = [&] {
        if (ansi.empty()) return;
        int n = static_cast<int>(ansi.size());
        std::wstring decoded(ansi.size(), 0);
        int used = MultiByteToWideChar(group.codePage, 0, ansi.data(), n, decoded.data(), n);
        if (used > 0) out.append(decoded.data(), static_cast<size_t>(used));
        else out += L'\xfffd';
        ansi.clear();
    };
    cut = true;
    if (!s.starts_with("{\\rtf")) return {};
    for (size_t i = 0; i < s.size();) {
        const char c = s[i++];
        if (c == '\r' || c == '\n') continue;
        if (!c) break;
        if (c == '{' || c == '}') {
            flush();
            fallback = 0;
            if (c == '{') {
                if (depth == stack.size()) break;
                stack[depth++] = group;
            } else {
                if (!depth) break;
                group = stack[--depth];
                if (!depth) { cut = false; break; }
            }
            continue;
        }
        auto consume = [&] {
            if (!fallback) return group.skip;
            --fallback;
            return true;
        };
        if (c != '\\') {
            if (!consume()) ansi += c;
            continue;
        }
        if (i == s.size()) break;
        if (!letter(s[i])) {
            const char symbol = s[i++];
            if (symbol == '\'') {
                unsigned octet{};
                if (i + 2 > s.size() || !number(s.substr(i, 2), octet, 16)) break;
                i += 2;
                if (!consume()) ansi += static_cast<char>(octet);
            } else if (symbol == '*') {
                flush();
                group.skip = true;
            } else if (!consume()) {
                if (symbol == '\\' || symbol == '{' || symbol == '}') ansi += symbol;
                else if (symbol == '~') ansi += ' ';
                else if (symbol == '_') ansi += '-';
            }
            continue;
        }
        flush();
        const auto begin = i;
        while (i < s.size() && letter(s[i])) ++i;
        const auto word = s.substr(begin, i - begin);
        const auto sign = i;
        if (i < s.size() && s[i] == '-') ++i;
        while (i < s.size() && digit(s[i])) ++i;
        const bool parameter = i != sign;
        int value{};
        if (parameter && !number(s.substr(sign, i - sign), value)) break;
        if (i < s.size() && s[i] == ' ') ++i;
        if (word == "bin") {
            if (!parameter || value < 0 || static_cast<size_t>(value) > s.size() - i) break;
            i += static_cast<size_t>(value);
        }
        if (consume()) continue;
        if (oneOf(word, {"fonttbl","colortbl","stylesheet","info","pict","object","objdata",
                         "fldinst","filetbl","listtable","listoverridetable","datastore",
                         "header","footer","generator","themedata","xmlnstbl","nonshppict",
                         "shppict","annotation","pntext","listtext","rsidtbl"})) {
            group.skip = true;
        } else if (word == "ansicpg") {
            if (value <= 0 || !IsValidCodePage(static_cast<UINT>(value))) break;
            group.codePage = static_cast<UINT>(value);
        } else if (word == "uc") {
            if (!parameter || value < 0 || value > 65535) break;
            group.uc = value;
        } else if (word == "u") {
            if (!parameter || value < -32768 || value > 65535) break;
            out += static_cast<wchar_t>(value < 0 ? value + 65536 : value);
            fallback = group.uc;
        } else if (word == "par" || word == "line") out += L'\n';
        else if (word == "tab") out += L'\t';
        else if (word == "emdash") out += L'\u2014';
        else if (word == "endash") out += L'\u2013';
        else if (word == "bullet") out += L'\u2022';
    }
    flush();
    return out;
}

std::wstring compact(std::wstring_view input, bool singleLine) {
    std::wstring out;
    wchar_t space{};
    for (auto c : input) {
        if (c <= L' ' || c == 0xa0 || c == 0x3000) {
            if (!singleLine && (c == L'\n' || c == L'\r')) space = L'\n';
            else if (space != L'\n' && !singleLine && c == L'\t') space = L'\t';
            else if (!space) space = L' ';
            continue;
        }
        if (space && !out.empty()) out += space;
        space = 0;
        out += c;
    }
    return out;
}
}

TextSummary summarizeText(View kind, View bytes, size_t originalSize) {
    bytes = bytes.substr(0, summaryWindow);
    TextSummary result;
    result.truncated = originalSize > bytes.size();
    if (kind == "text") {
        if (const auto zero = bytes.find('\0'); zero != bytes.npos) {
            bytes = bytes.substr(0, zero);
            result.truncated = true;
        }
        result.text = detail::utf16ToUtf8(detail::utf8ToUtf16(bytes));
    } else {
        require(kind == "html" || kind == "rtf");
        auto plain = kind == "html" ? htmlText(bytes, originalSize, result.truncated)
                                    : rtfText(bytes, result.truncated);
        result.text = detail::utf16ToUtf8(compact(plain, false));
    }
    constexpr size_t limit = 12288;
    if (result.text.size() > limit) {
        size_t end = limit;
        while ((result.text[end] & 0xc0) == 0x80) --end;
        result.text.resize(end);
        result.truncated = true;
    }
    return result;
}

std::string listPreview(View text) {
    auto wide = compact(detail::utf8ToUtf16(text), true);
    return detail::utf16ToUtf8(detail::truncateSafeUtf16(wide, 256));
}

std::string filePreview(View name) {
    auto wide = detail::utf8ToUtf16(name);
    return detail::utf16ToUtf8(detail::truncateSafeUtf16(wide, 256));
}

FileSummary summarizeFiles(View bytes, uint32_t validatedCount) {
    bytes = bytes.substr(0, summaryWindow);
    DROPFILES header{};
    require(bytes.size() >= sizeof(header));
    std::memcpy(&header, bytes.data(), sizeof(header));
    require(header.fWide && header.pFiles >= sizeof(header) && header.pFiles % 2 == 0 &&
            header.pFiles <= bytes.size() - 2 * sizeof(wchar_t));
    std::wstring wide((bytes.size() - header.pFiles) / sizeof(wchar_t), 0);
    std::memcpy(wide.data(), bytes.data() + header.pFiles, wide.size() * sizeof(wchar_t));
    FileSummary files;
    size_t pos{};
    while (pos < wide.size() && wide[pos]) {
        const auto end = wide.find(L'\0', pos);
        if (end == wide.npos) { pos = wide.size(); break; }
        if (files.fileCount < 32) {
            files.paths.emplace_back(detail::utf16ToUtf8(std::wstring_view(wide).substr(pos, end - pos)));
        }
        ++files.fileCount;
        pos = end + 1;
    }
    require(files.fileCount > 0);
    if (pos == wide.size()) {
        // Large drops may end mid-path. Only trust a total from validated capture or file_meta.
        require(bytes.size() == summaryWindow && validatedCount >= files.fileCount);
        files.fileCount = validatedCount;
    }
    View path = files.paths.front();
    constexpr View separators = "\\/";
    while (path.size() > 1 && separators.find(path.back()) != View::npos &&
           path[path.size() - 2] != ':') path.remove_suffix(1);
    const auto slash = path.find_last_of(separators);
    if (slash == View::npos || slash + 1 == path.size()) files.firstFileName = path;
    else {
        files.firstFileName = path.substr(slash + 1);
        const bool root = slash == 0 || path[slash - 1] == ':';
        files.parentDir = path.substr(0, slash + (root ? 1 : 0));
    }
    return files;
}
}
