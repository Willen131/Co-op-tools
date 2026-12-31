// Purpose: Zero-dependency RFC 8259 JSON DOM and canonical serializer
// Entry: Json::dump, parse_json
// Layer: L4 todo_sync
// Thread: Caller confined
// Ownership: Value semantics, bounded parse depth
// License: GPL-3.0
#include "json.h"
#include <windows.h>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <stdexcept>

namespace coop::todo_sync::json {
namespace {
const std::string& empty_str() {
    static const std::string s;
    return s;
}
const Json& null_json() {
    static const Json n;
    return n;
}
void append_utf8(std::string& out, std::uint32_t cp) {
    if (cp <= 0x7Fu) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FFu) {
        out.push_back(static_cast<char>(0xC0u | (cp >> 6u)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0xFFFFu) {
        out.push_back(static_cast<char>(0xE0u | (cp >> 12u)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6u) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else {
        out.push_back(static_cast<char>(0xF0u | (cp >> 18u)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 12u) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6u) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
}
void dump_impl(const Json& v, std::string& out, int indent, int depth) {
    const auto nl = [&](int lvl) {
        if (indent >= 0) {
            out.push_back('\n');
            out.append(static_cast<std::size_t>(indent * lvl), ' ');
        }
    };
    if (v.is_null()) {
        out.append("null");
    } else if (v.is_bool()) {
        out.append(v.as_bool() ? "true" : "false");
    } else if (v.is_int()) {
        char buf[32]{};
        auto [p, ec] = std::to_chars(buf, buf + sizeof(buf), v.as_int());
        if (ec == std::errc{}) out.append(buf, static_cast<std::size_t>(p - buf));
        else out.push_back('0');
    } else if (v.is_double()) {
        const double d = v.as_double();
        if (!std::isfinite(d)) { out.append("null"); return; }
        char buf[64]{};
        // Preserve the upstream canonical JSON distinction between integer and float.
        const bool fixed = d == 0 || (std::abs(d) >= 1e-4 && std::abs(d) < 1e15);
        auto [p, ec] = std::to_chars(buf, buf + sizeof(buf), d,
            fixed ? std::chars_format::fixed : std::chars_format::scientific);
        if (ec == std::errc{}) {
            const std::string_view number(buf, static_cast<std::size_t>(p - buf));
            out.append(number);
            if (fixed && number.find('.') == std::string_view::npos) out.append(".0");
        }
        else out.push_back('0');
    } else if (v.is_string()) {
        out.push_back('"');
        out.append(escape_json_string(v.as_string()));
        out.push_back('"');
    } else if (v.is_array()) {
        const auto& arr = v.as_array();
        if (arr.empty()) { out.append("[]"); return; }
        out.push_back('[');
        for (std::size_t i = 0; i < arr.size(); ++i) {
            if (i > 0) out.push_back(',');
            nl(depth + 1);
            dump_impl(arr[i], out, indent, depth + 1);
        }
        nl(depth);
        out.push_back(']');
    } else {
        const auto& obj = v.as_object();
        if (obj.empty()) { out.append("{}"); return; }
        out.push_back('{');
        bool first = true;
        for (const auto& [k, val] : obj) {
            if (!first) out.push_back(',');
            first = false;
            nl(depth + 1);
            out.push_back('"');
            out.append(escape_json_string(k));
            out.append(indent >= 0 ? "\": " : "\":");
            dump_impl(val, out, indent, depth + 1);
        }
        nl(depth);
        out.push_back('}');
    }
}
} // namespace

std::string escape_json_string(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char ch : s) {
        switch (ch) {
            case '"': out.append("\\\""); break;
            case '\\': out.append("\\\\"); break;
            case '\b': out.append("\\b"); break;
            case '\f': out.append("\\f"); break;
            case '\n': out.append("\\n"); break;
            case '\r': out.append("\\r"); break;
            case '\t': out.append("\\t"); break;
            default:
                if (ch < 0x20u) {
                    char buf[8]{};
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(ch));
                    out.append(buf);
                } else {
                    out.push_back(static_cast<char>(ch));
                }
                break;
        }
    }
    return out;
}

const std::string& Json::as_string() const { return is_string() ? std::get<std::string>(data_) : empty_str(); }
std::string Json::string_or(std::string_view fallback) const {
    return is_string() ? std::get<std::string>(data_) : std::string(fallback);
}
Json::Array& Json::as_array() {
    if (!is_array()) data_ = Array{};
    return std::get<Array>(data_);
}
const Json::Array& Json::as_array() const {
    if (!is_array()) throw std::logic_error("json value is not an array");
    return std::get<Array>(data_);
}
Json::Object& Json::as_object() {
    if (!is_object()) data_ = Object{};
    return std::get<Object>(data_);
}
const Json::Object& Json::as_object() const {
    if (!is_object()) throw std::logic_error("json value is not an object");
    return std::get<Object>(data_);
}
bool Json::contains(const std::string& key) const noexcept {
    return is_object() && std::get<Object>(data_).find(key) != std::get<Object>(data_).end();
}
const Json* Json::find(const std::string& key) const noexcept {
    if (!is_object()) return nullptr;
    const auto& obj = std::get<Object>(data_);
    const auto it = obj.find(key);
    return it == obj.end() ? nullptr : &it->second;
}
Json* Json::find(const std::string& key) noexcept {
    if (!is_object()) return nullptr;
    auto& obj = std::get<Object>(data_);
    const auto it = obj.find(key);
    return it == obj.end() ? nullptr : &it->second;
}
Json& Json::operator[](const std::string& key) {
    if (!is_object()) data_ = Object{};
    return std::get<Object>(data_)[key];
}
const Json& Json::at_or_null(const std::string& key) const noexcept {
    const auto* p = find(key);
    return p ? *p : null_json();
}
void Json::erase(const std::string& key) noexcept {
    if (is_object()) std::get<Object>(data_).erase(key);
}
std::string Json::get_string(const std::string& key, std::string_view fallback) const {
    const auto* p = find(key);
    return (p && p->is_string()) ? p->as_string() : std::string(fallback);
}
bool Json::get_bool(const std::string& key, bool fallback) const noexcept {
    const auto* p = find(key);
    return (p && p->is_bool()) ? p->as_bool() : fallback;
}
std::int64_t Json::get_int(const std::string& key, std::int64_t fallback) const noexcept {
    const auto* p = find(key);
    return (p && p->is_number()) ? p->as_int() : fallback;
}
void Json::wipe_strings() noexcept {
    if (auto* text = std::get_if<std::string>(&data_); text && !text->empty())
        SecureZeroMemory(text->data(), text->size());
    if (auto* arr = std::get_if<Array>(&data_)) for (auto& item : *arr) item.wipe_strings();
    if (auto* obj = std::get_if<Object>(&data_)) for (auto& item : *obj) item.second.wipe_strings();
}
std::string Json::dump(int indent) const {
    std::string out;
    dump_impl(*this, out, indent, 0);
    return out;
}

namespace {
class Parser {
    std::string_view in_;
    std::size_t pos_{};
    std::size_t max_depth_;
    std::string err_;

    void skip_ws() noexcept {
        while (pos_ < in_.size()) {
            const char c = in_[pos_];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') ++pos_;
            else break;
        }
    }
    bool fail(std::string_view msg) { err_.assign(msg); return false; }
    bool hex4(std::uint32_t& out) noexcept {
        if (pos_ + 4 > in_.size()) return false;
        out = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = in_[pos_ + static_cast<std::size_t>(i)];
            out <<= 4u;
            if (c >= '0' && c <= '9') out |= static_cast<std::uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f') out |= static_cast<std::uint32_t>(10 + c - 'a');
            else if (c >= 'A' && c <= 'F') out |= static_cast<std::uint32_t>(10 + c - 'A');
            else return false;
        }
        pos_ += 4;
        return true;
    }
    bool parse_string(std::string& out) {
        if (pos_ >= in_.size() || in_[pos_] != '"') return fail("expected string");
        ++pos_;
        out.clear();
        while (pos_ < in_.size()) {
            const unsigned char c = static_cast<unsigned char>(in_[pos_++]);
            if (c == '"') return true;
            if (c < 0x20u) return fail("unescaped control char");
            if (c != '\\') { out.push_back(static_cast<char>(c)); continue; }
            if (pos_ >= in_.size()) return fail("truncated escape");
            const char esc = in_[pos_++];
            switch (esc) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u': {
                    std::uint32_t cp = 0;
                    if (!hex4(cp)) return fail("invalid unicode escape");
                    if (cp >= 0xD800u && cp <= 0xDBFFu) {
                        if (pos_ + 2 > in_.size() || in_[pos_] != '\\' || in_[pos_ + 1] != 'u')
                            return fail("missing low surrogate");
                        pos_ += 2;
                        std::uint32_t lo = 0;
                        if (!hex4(lo) || lo < 0xDC00u || lo > 0xDFFFu) return fail("invalid low surrogate");
                        cp = 0x10000u + (((cp - 0xD800u) << 10u) | (lo - 0xDC00u));
                    } else if (cp >= 0xDC00u && cp <= 0xDFFFu) {
                        return fail("unexpected low surrogate");
                    }
                    append_utf8(out, cp);
                    break;
                }
                default: return fail("invalid escape");
            }
        }
        return fail("unterminated string");
    }
    bool parse_number(Json& out) {
        const std::size_t start = pos_;
        if (pos_ < in_.size() && in_[pos_] == '-') ++pos_;
        if (pos_ >= in_.size()) return fail("truncated number");
        if (in_[pos_] == '0') ++pos_;
        else if (in_[pos_] >= '1' && in_[pos_] <= '9') {
            while (pos_ < in_.size() && in_[pos_] >= '0' && in_[pos_] <= '9') ++pos_;
        } else return fail("invalid number");
        bool is_float = false;
        if (pos_ < in_.size() && in_[pos_] == '.') {
            is_float = true;
            ++pos_;
            if (pos_ >= in_.size() || in_[pos_] < '0' || in_[pos_] > '9') return fail("invalid fraction");
            while (pos_ < in_.size() && in_[pos_] >= '0' && in_[pos_] <= '9') ++pos_;
        }
        if (pos_ < in_.size() && (in_[pos_] == 'e' || in_[pos_] == 'E')) {
            is_float = true;
            ++pos_;
            if (pos_ < in_.size() && (in_[pos_] == '+' || in_[pos_] == '-')) ++pos_;
            if (pos_ >= in_.size() || in_[pos_] < '0' || in_[pos_] > '9') return fail("invalid exponent");
            while (pos_ < in_.size() && in_[pos_] >= '0' && in_[pos_] <= '9') ++pos_;
        }
        const std::string_view slice = in_.substr(start, pos_ - start);
        if (!is_float) {
            std::int64_t iv = 0;
            auto [p, ec] = std::from_chars(slice.data(), slice.data() + slice.size(), iv);
            if (ec == std::errc{} && p == slice.data() + slice.size()) {
                out = Json(iv);
                return true;
            }
        }
        double dv = 0.0;
        auto [p, ec] = std::from_chars(slice.data(), slice.data() + slice.size(), dv);
        if (ec != std::errc{} || p != slice.data() + slice.size() || !std::isfinite(dv))
            return fail("number out of range");
        out = Json(dv);
        return true;
    }
    bool parse_value(Json& out, std::size_t depth) {
        if (depth > max_depth_) return fail("json nesting limit exceeded");
        skip_ws();
        if (pos_ >= in_.size()) return fail("unexpected end of json");
        const char c = in_[pos_];
        if (c == '{') {
            ++pos_;
            Json::Object obj;
            skip_ws();
            if (pos_ < in_.size() && in_[pos_] == '}') { ++pos_; out = Json(std::move(obj)); return true; }
            for (;;) {
                skip_ws();
                std::string key;
                if (!parse_string(key)) return false;
                skip_ws();
                if (pos_ >= in_.size() || in_[pos_] != ':') return fail("expected colon");
                ++pos_;
                Json val;
                if (!parse_value(val, depth + 1)) return false;
                if (!obj.emplace(std::move(key), std::move(val)).second) return fail("duplicate object key");
                skip_ws();
                if (pos_ >= in_.size()) return fail("unterminated object");
                if (in_[pos_] == '}') { ++pos_; out = Json(std::move(obj)); return true; }
                if (in_[pos_] != ',') return fail("expected comma or closing brace");
                ++pos_;
            }
        }
        if (c == '[') {
            ++pos_;
            Json::Array arr;
            skip_ws();
            if (pos_ < in_.size() && in_[pos_] == ']') { ++pos_; out = Json(std::move(arr)); return true; }
            for (;;) {
                Json val;
                if (!parse_value(val, depth + 1)) return false;
                arr.push_back(std::move(val));
                skip_ws();
                if (pos_ >= in_.size()) return fail("unterminated array");
                if (in_[pos_] == ']') { ++pos_; out = Json(std::move(arr)); return true; }
                if (in_[pos_] != ',') return fail("expected comma or closing bracket");
                ++pos_;
            }
        }
        if (c == '"') {
            std::string s;
            if (!parse_string(s)) return false;
            out = Json(std::move(s));
            return true;
        }
        if (in_.substr(pos_, 4) == "true") { pos_ += 4; out = Json(true); return true; }
        if (in_.substr(pos_, 5) == "false") { pos_ += 5; out = Json(false); return true; }
        if (in_.substr(pos_, 4) == "null") { pos_ += 4; out = Json(nullptr); return true; }
        if (c == '-' || (c >= '0' && c <= '9')) return parse_number(out);
        return fail("unexpected token");
    }
public:
    Parser(std::string_view input, std::size_t max_depth) : in_(input), max_depth_(max_depth) {}
    bool run(Json& out, std::string& out_error) {
        if (!parse_value(out, 0)) { out_error = std::move(err_); return false; }
        skip_ws();
        if (pos_ != in_.size()) { out_error = "trailing characters after json"; return false; }
        return true;
    }
};
} // namespace

bool parse_json(std::string_view input, Json& out, std::string& out_error, std::size_t max_depth) {
    out = Json{};
    out_error.clear();
    if (input.find('\0') != std::string_view::npos) { out_error = "embedded nul byte"; return false; }
    Parser p(input, max_depth);
    return p.run(out, out_error);
}

} // namespace coop::todo_sync::json
