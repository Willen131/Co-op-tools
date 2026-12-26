// Purpose: Bounded plain text transforms without shell, file or network access
// Entry: clean
// Layer: L4 dev_inspector
// Thread: Any, stateless
// Ownership: Module scoped, no persistent data
// License: GPL-3.0
#include "internal.h"
#include <cctype>
namespace coop::dev_inspector {
namespace {
constexpr size_t limit = 1024 * 1024;
constexpr View alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
std::string encode(View text) {
    std::string out;
    out.reserve(((text.size() + 2) / 3) * 4);
    unsigned acc = 0, bits = 0;
    for (unsigned char c : text) {
        acc = (acc << 8) | c;
        bits += 8;
        while (bits >= 6) {
            bits -= 6;
            out += alphabet[(acc >> bits) & 63];
        }
    }
    if (bits)
        out += alphabet[(acc << (6 - bits)) & 63];
    while (out.size() % 4)
        out += '=';
    return out;
}
std::optional<std::string> decode(View text) {
    std::string out;
    out.reserve((text.size() / 4) * 3);
    unsigned acc = 0, bits = 0;
    size_t pad = 0;
    for (char c : text) {
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r')
            continue;
        if (c == '=') {
            if (++pad > 2)
                return {};
            continue;
        }
        const auto v = alphabet.find(c);
        if (pad || v == View::npos)
            return {};
        acc = (acc << 6) | static_cast<unsigned>(v);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out += static_cast<char>((acc >> bits) & 255);
        }
    }
    if (bits == 6 || pad * 2 != bits || (acc & ((1u << bits) - 1)) || out.empty() ||
        out.find('\0') != View::npos ||
        !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, out.data(), static_cast<int>(out.size()), nullptr, 0))
        return {};
    return out;
}
bool tracking(View key) {
    constexpr View names[]{"spm", "spm_id_from", "fbclid", "gclid", "dclid", "msclkid", "twclid",
                           "igshid", "mc_cid", "mc_eid", "yclid", "_hsenc", "_hsmi", "mkt_tok"};
    char decoded[sizeof("spm_id_from") - 1]{};
    size_t length{};
    while (!key.empty()) {
        if (length == sizeof(decoded))
            return false;
        unsigned char c = static_cast<unsigned char>(key.front());
        key.remove_prefix(1);
        if (c == '%') {
            if (key.size() < 2)
                return false;
            auto [p, e] = std::from_chars(key.data(), key.data() + 2, c, 16);
            if (e != std::errc{} || p != key.data() + 2)
                return false;
            key.remove_prefix(2);
        }
        decoded[length++] = static_cast<char>(std::tolower(c));
        if (length == 4 && View(decoded, length) == "utm_")
            return true;
    }
    return std::ranges::find(names, View(decoded, length)) != std::end(names);
}
std::string strip(View input) {
    std::string out;
    out.reserve(input.size());
    while (!input.empty()) {
        const auto end = input.find_first_of(" \r\n\t<>\"");
        auto token = input.substr(0, end);
        size_t lead = 0;
        while (lead < token.size() && View("(['").find(token[lead]) != View::npos)
            ++lead;
        if (lead) {
            out += token.substr(0, lead);
            token.remove_prefix(lead);
        }
        if (const auto md = token.find("]("); md != View::npos) {
            const auto after = token.substr(md + 2);
            if ((after.size() >= 7 && !_strnicmp(after.data(), "http://", 7)) ||
                (after.size() >= 8 && !_strnicmp(after.data(), "https://", 8))) {
                out += token.substr(0, md + 2);
                token = after;
            }
        }
        const bool isUrl = (token.size() >= 7 && !_strnicmp(token.data(), "http://", 7)) ||
                           (token.size() >= 8 && !_strnicmp(token.data(), "https://", 8));
        size_t trail = 0;
        if (isUrl) {
            size_t parenOpen = 0, parenClose = 0, brkOpen = 0, brkClose = 0;
            for (char ch : token) {
                if (ch == '(') ++parenOpen;
                else if (ch == ')') ++parenClose;
                else if (ch == '[') ++brkOpen;
                else if (ch == ']') ++brkClose;
            }
            while (trail < token.size()) {
                const char c = token[token.size() - 1 - trail];
                if (c == ')') {
                    if (parenClose <= parenOpen) break;
                    --parenClose;
                    ++trail;
                } else if (c == ']') {
                    if (brkClose <= brkOpen) break;
                    --brkClose;
                    ++trail;
                } else if (View(",;'.").find(c) != View::npos) {
                    ++trail;
                } else
                    break;
            }
        }
        auto url = token.substr(0, token.size() - trail);
        const auto suffix = token.substr(token.size() - trail);
        const auto q = url.find('?'), hash = url.find('#');
        if (isUrl && q < hash) {
            const auto base = url.substr(0, q);
            const auto query = url.substr(q + 1, hash - q - 1);
            bool removed = false;
            std::string kept;
            kept.reserve(query.size() + 1);
            auto params = query;
            bool first = true;
            for (;;) {
                const auto amp = params.find('&');
                auto part = params.substr(0, amp);
                if (tracking(part.substr(0, part.find('=')))) {
                    removed = true;
                } else if (!part.empty()) {
                    kept += first ? '?' : '&';
                    first = false;
                    kept += part;
                }
                if (amp == View::npos)
                    break;
                params.remove_prefix(amp + 1);
            }
            if (removed) {
                out += base;
                out += kept;
                if (hash != View::npos)
                    out += url.substr(hash);
            } else {
                out += url;
            }
        } else {
            out += url;
        }
        out += suffix;
        if (end == View::npos)
            break;
        out += input[end];
        input.remove_prefix(end + 1);
    }
    return out;
}
// Token-preserving JSON writer. Never round integers, reorder members or discard duplicate keys.
struct Json {
    View rest;
    std::string out;
    char peek() const { return rest.empty() ? 0 : rest.front(); }
    void ws() {
        while (peek() && View(" \t\r\n").find(peek()) != View::npos)
            rest.remove_prefix(1);
    }
    bool take(char c) {
        if (peek() != c)
            return false;
        out += c;
        rest.remove_prefix(1);
        return true;
    }
    bool string() {
        if (!take('"'))
            return false;
        while (!rest.empty()) {
            if (take('"'))
                return true;
            if (take('\\')) {
                if (take('u')) {
                    for (int i = 0; i < 4; ++i)
                        if (!std::isxdigit(static_cast<unsigned char>(peek())) || !take(peek()))
                            return false;
                } else if (View("\"\\/bfnrt").find(peek()) == View::npos || !take(peek()))
                    return false;
            } else if (static_cast<unsigned char>(peek()) < 32 || !take(peek()))
                return false;
        }
        return false;
    }
    bool digits() {
        const auto before = rest.size();
        while (peek() >= '0' && peek() <= '9')
            take(peek());
        return before != rest.size();
    }
    void line(unsigned depth) {
        out += "\r\n";
        out.append(depth * 2, ' ');
    }
    bool value(unsigned depth) {
        ws();
        if (depth > 64 || out.size() > 4 * limit)
            return false;
        if (peek() == '"')
            return string();
        const bool object = peek() == '{';
        if (take('{') || take('[')) {
            const char last = object ? '}' : ']';
            ws();
            if (take(last))
                return true;
            do {
                ws();
                line(depth + 1);
                if (object) {
                    if (!string())
                        return false;
                    ws();
                    if (!take(':'))
                        return false;
                    out += ' ';
                }
                if (!value(depth + 1))
                    return false;
                ws();
            } while (take(','));
            line(depth);
            return take(last);
        }
        for (View word : {"null", "false", "true"})
            if (rest.starts_with(word)) {
                out += word;
                rest.remove_prefix(word.size());
                return true;
            }
        take('-');
        if (!take('0') && !digits())
            return false;
        if (take('.') && !digits())
            return false;
        if (take('e') || take('E')) {
            if (!take('-'))
                take('+');
            if (!digits())
                return false;
        }
        return true;
    }
};
} // namespace
std::optional<std::string> clean(View mode, View text) {
    if (text.empty() || text.size() > limit || text.find('\0') != View::npos ||
        !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), nullptr,
                             0))
        return {};
    if (mode == "plain")
        return std::string(text);
    if (mode == "utm")
        return strip(text);
    if (mode == "encode")
        return encode(text);
    if (mode == "base64")
        return decode(text);
    if (mode == "json") {
        Json json{text, {}};
        if (!json.value(0))
            return {};
        json.ws();
        if (!json.rest.empty() || json.out.size() > 4 * limit)
            return {};
        return std::move(json.out);
    }
    if (mode == "timestamp") {
        long long ms = 0;
        if (!parse(text, ms))
            return {};
        if (text.size() - (text.front() == '-') <= 10)
            ms *= 1000;
        if (ms < -11644473600000LL || ms > 253402300799999LL)
            return {};
        const auto ticks = static_cast<unsigned long long>(ms + 11644473600000LL) * 10000;
        const FILETIME ft{static_cast<DWORD>(ticks), static_cast<DWORD>(ticks >> 32)};
        SYSTEMTIME t{};
        if (!FileTimeToSystemTime(&ft, &t))
            return {};
        return std::format("{:04}-{:02}-{:02}T{:02}:{:02}:{:02}.{:03}Z", t.wYear, t.wMonth, t.wDay, t.wHour,
                           t.wMinute, t.wSecond, t.wMilliseconds);
    }
    return {};
}
} // namespace coop::dev_inspector
