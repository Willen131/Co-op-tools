// Purpose: Zero-dependency JSON DOM for coop-tools-cli and stdio MCP server
// Entry: coop::cli::Json::dump, parse_json
// Layer: L5 cli
// Thread: Caller confined
// Ownership: Value semantics, bounded nesting depth
// License: GPL-3.0
#include "cli_json.h"
#include <windows.h>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <stdexcept>

namespace coop::cli {
namespace {
const std::string& empty_s() { static const std::string s; return s; }
const Json& null_j() { static const Json n; return n; }
void append_utf8(std::string& out, std::uint32_t cp) {
    if (cp <= 0x7Fu) out.push_back(static_cast<char>(cp));
    else if (cp <= 0x7FFu) {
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
void escape_str(std::string_view s, std::string& out) {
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
                if (ch < 0x20u) { char b[8]{}; std::snprintf(b, sizeof(b), "\\u%04x", unsigned(ch)); out.append(b); }
                else out.push_back(static_cast<char>(ch));
                break;
        }
    }
}
void dump_impl(const Json& v, std::string& out, int indent, int depth) {
    const auto nl = [&](int lvl) { if (indent >= 0) { out.push_back('\n'); out.append(static_cast<std::size_t>(indent * lvl), ' '); } };
    if (v.is_null()) out.append("null");
    else if (v.is_bool()) out.append(v.as_bool() ? "true" : "false");
    else if (v.is_int()) { char b[32]{}; auto [p, ec] = std::to_chars(b, b + 32, v.as_int()); out.append(b, ec == std::errc{} ? static_cast<std::size_t>(p - b) : 0u); }
    else if (v.is_double()) {
        if (!std::isfinite(v.as_double())) { out.append("null"); return; }
        char b[64]{}; auto [p, ec] = std::to_chars(b, b + 64, v.as_double());
        out.append(b, ec == std::errc{} ? static_cast<std::size_t>(p - b) : 0u);
    } else if (v.is_string()) { out.push_back('"'); escape_str(v.as_string(), out); out.push_back('"'); }
    else if (v.is_array()) {
        const auto& a = v.as_array();
        if (a.empty()) { out.append("[]"); return; }
        out.push_back('[');
        for (std::size_t i = 0; i < a.size(); ++i) { if (i) out.push_back(','); nl(depth + 1); dump_impl(a[i], out, indent, depth + 1); }
        nl(depth); out.push_back(']');
    } else {
        const auto& o = v.as_object();
        if (o.empty()) { out.append("{}"); return; }
        out.push_back('{');
        bool first = true;
        for (const auto& [k, val] : o) {
            if (!first) out.push_back(',');
            first = false; nl(depth + 1);
            out.push_back('"'); escape_str(k, out); out.append(indent >= 0 ? "\": " : "\":");
            dump_impl(val, out, indent, depth + 1);
        }
        nl(depth); out.push_back('}');
    }
}
} // namespace

const std::string& Json::as_string() const { return is_string() ? std::get<std::string>(data_) : empty_s(); }
Json::Array& Json::as_array() { if (!is_array()) data_ = Array{}; return std::get<Array>(data_); }
const Json::Array& Json::as_array() const { if (!is_array()) throw std::logic_error("not array"); return std::get<Array>(data_); }
Json::Object& Json::as_object() { if (!is_object()) data_ = Object{}; return std::get<Object>(data_); }
const Json::Object& Json::as_object() const { if (!is_object()) throw std::logic_error("not object"); return std::get<Object>(data_); }
bool Json::contains(const std::string& key) const noexcept { return is_object() && std::get<Object>(data_).count(key) > 0; }
const Json* Json::find(const std::string& key) const noexcept {
    if (!is_object()) return nullptr;
    const auto& o = std::get<Object>(data_);
    const auto it = o.find(key);
    return it == o.end() ? nullptr : &it->second;
}
Json& Json::operator[](const std::string& key) { if (!is_object()) data_ = Object{}; return std::get<Object>(data_)[key]; }
const Json& Json::at_or_null(const std::string& key) const noexcept { const auto* p = find(key); return p ? *p : null_j(); }
std::string Json::get_string(const std::string& key, std::string_view fb) const {
    const auto* p = find(key); return (p && p->is_string()) ? p->as_string() : std::string(fb);
}
bool Json::get_bool(const std::string& key, bool fb) const noexcept {
    const auto* p = find(key); return (p && p->is_bool()) ? p->as_bool() : fb;
}
std::int64_t Json::get_int(const std::string& key, std::int64_t fb) const noexcept {
    const auto* p = find(key); return (p && p->is_number()) ? p->as_int() : fb;
}
void Json::wipe_strings() noexcept {
    if (auto* s = std::get_if<std::string>(&data_); s && !s->empty()) SecureZeroMemory(s->data(), s->size());
    if (auto* a = std::get_if<Array>(&data_)) for (auto& item : *a) item.wipe_strings();
    if (auto* o = std::get_if<Object>(&data_)) for (auto& [_, v] : *o) v.wipe_strings();
}
std::string Json::dump(int indent) const { std::string out; dump_impl(*this, out, indent, 0); return out; }

namespace {
class Parser {
    std::string_view in_;
    std::size_t pos_{}, max_depth_;
    std::string err_;
    void ws() noexcept { while (pos_ < in_.size() && (in_[pos_] == ' ' || in_[pos_] == '\t' || in_[pos_] == '\r' || in_[pos_] == '\n')) ++pos_; }
    bool fail(std::string_view m) { err_.assign(m); return false; }
    bool hex4(std::uint32_t& out) noexcept {
        if (pos_ + 4 > in_.size()) return false;
        out = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = in_[pos_ + static_cast<std::size_t>(i)]; out <<= 4u;
            if (c >= '0' && c <= '9') out |= static_cast<std::uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f') out |= static_cast<std::uint32_t>(10 + c - 'a');
            else if (c >= 'A' && c <= 'F') out |= static_cast<std::uint32_t>(10 + c - 'A');
            else return false;
        }
        pos_ += 4; return true;
    }
    bool str(std::string& out) {
        if (pos_ >= in_.size() || in_[pos_] != '"') return fail("expected string");
        ++pos_; out.clear();
        while (pos_ < in_.size()) {
            const unsigned char c = static_cast<unsigned char>(in_[pos_++]);
            if (c == '"') return true;
            if (c < 0x20u) return fail("control char");
            if (c >= 0x80u) {
                // RFC 3629. Restrict the second byte for overlong sequences,
                // UTF-16 surrogates and code points above U+10FFFF.
                if (c < 0xC2u || c > 0xF4u) return fail("invalid UTF-8");
                const std::size_t tail = c < 0xE0u ? 1u : c < 0xF0u ? 2u : 3u;
                if (in_.size() - pos_ < tail) return fail("truncated UTF-8");
                const auto second = static_cast<unsigned char>(in_[pos_]);
                if ((c == 0xE0u && second < 0xA0u) || (c == 0xEDu && second >= 0xA0u) ||
                    (c == 0xF0u && second < 0x90u) || (c == 0xF4u && second >= 0x90u))
                    return fail("invalid UTF-8");
                for (std::size_t i = 0; i < tail; ++i) {
                    if ((static_cast<unsigned char>(in_[pos_ + i]) & 0xC0u) != 0x80u)
                        return fail("invalid UTF-8");
                }
                out.append(in_.data() + pos_ - 1, tail + 1);
                pos_ += tail;
                continue;
            }
            if (c != '\\') { out.push_back(static_cast<char>(c)); continue; }
            if (pos_ >= in_.size()) return fail("truncated escape");
            const char e = in_[pos_++];
            switch (e) {
                case '"': out.push_back('"'); break; case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break; case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break; case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break; case 't': out.push_back('\t'); break;
                case 'u': {
                    std::uint32_t cp = 0; if (!hex4(cp)) return fail("bad unicode");
                    if (cp >= 0xD800u && cp <= 0xDBFFu) {
                        if (pos_ + 2 > in_.size() || in_[pos_] != '\\' || in_[pos_ + 1] != 'u') return fail("missing surrogate");
                        pos_ += 2; std::uint32_t lo = 0;
                        if (!hex4(lo) || lo < 0xDC00u || lo > 0xDFFFu) return fail("bad surrogate");
                        cp = 0x10000u + (((cp - 0xD800u) << 10u) | (lo - 0xDC00u));
                    } else if (cp >= 0xDC00u && cp <= 0xDFFFu) return fail("unexpected surrogate");
                    append_utf8(out, cp); break;
                }
                default: return fail("bad escape");
            }
        }
        return fail("unterminated string");
    }
    bool num(Json& out) {
        const std::size_t st = pos_;
        if (pos_ < in_.size() && in_[pos_] == '-') ++pos_;
        if (pos_ >= in_.size()) return fail("truncated number");
        if (in_[pos_] == '0') ++pos_;
        else if (in_[pos_] >= '1' && in_[pos_] <= '9') while (pos_ < in_.size() && in_[pos_] >= '0' && in_[pos_] <= '9') ++pos_;
        else return fail("bad number");
        bool flt = false;
        if (pos_ < in_.size() && in_[pos_] == '.') {
            flt = true; ++pos_;
            if (pos_ >= in_.size() || in_[pos_] < '0' || in_[pos_] > '9') return fail("invalid fraction");
            while (pos_ < in_.size() && in_[pos_] >= '0' && in_[pos_] <= '9') ++pos_;
        }
        if (pos_ < in_.size() && (in_[pos_] == 'e' || in_[pos_] == 'E')) {
            flt = true; ++pos_;
            if (pos_ < in_.size() && (in_[pos_] == '+' || in_[pos_] == '-')) ++pos_;
            if (pos_ >= in_.size() || in_[pos_] < '0' || in_[pos_] > '9') return fail("invalid exponent");
            while (pos_ < in_.size() && in_[pos_] >= '0' && in_[pos_] <= '9') ++pos_;
        }
        const std::string_view sl = in_.substr(st, pos_ - st);
        if (!flt) {
            std::int64_t iv = 0; auto [p, ec] = std::from_chars(sl.data(), sl.data() + sl.size(), iv);
            if (ec == std::errc{} && p == sl.data() + sl.size()) { out = Json(iv); return true; }
        }
        double dv = 0.0; auto [p, ec] = std::from_chars(sl.data(), sl.data() + sl.size(), dv);
        if (ec != std::errc{} || p != sl.data() + sl.size() || !std::isfinite(dv)) return fail("number range");
        out = Json(dv); return true;
    }
    bool val(Json& out, std::size_t d) {
        if (d > max_depth_) return fail("nesting limit");
        ws(); if (pos_ >= in_.size()) return fail("unexpected eof");
        const char c = in_[pos_];
        if (c == '{') {
            ++pos_; Json::Object o; ws();
            if (pos_ < in_.size() && in_[pos_] == '}') { ++pos_; out = Json(std::move(o)); return true; }
            for (;;) {
                ws(); std::string k; if (!str(k)) return false;
                ws(); if (pos_ >= in_.size() || in_[pos_] != ':') return fail("expected colon");
                ++pos_; Json v; if (!val(v, d + 1)) return false;
                if (!o.emplace(std::move(k), std::move(v)).second) return fail("duplicate key");
                ws();
                if (pos_ >= in_.size()) return fail("unterminated object");
                if (in_[pos_] == '}') { ++pos_; out = Json(std::move(o)); return true; }
                if (in_[pos_] != ',') return fail("expected comma");
                ++pos_;
            }
        }
        if (c == '[') {
            ++pos_; Json::Array a; ws();
            if (pos_ < in_.size() && in_[pos_] == ']') { ++pos_; out = Json(std::move(a)); return true; }
            for (;;) {
                Json v; if (!val(v, d + 1)) return false; a.push_back(std::move(v)); ws();
                if (pos_ >= in_.size()) return fail("unterminated array");
                if (in_[pos_] == ']') { ++pos_; out = Json(std::move(a)); return true; }
                if (in_[pos_] != ',') return fail("expected comma");
                ++pos_;
            }
        }
        if (c == '"') { std::string s; if (!str(s)) return false; out = Json(std::move(s)); return true; }
        if (in_.substr(pos_, 4) == "true") { pos_ += 4; out = Json(true); return true; }
        if (in_.substr(pos_, 5) == "false") { pos_ += 5; out = Json(false); return true; }
        if (in_.substr(pos_, 4) == "null") { pos_ += 4; out = Json(nullptr); return true; }
        if (c == '-' || (c >= '0' && c <= '9')) return num(out);
        return fail("unexpected token");
    }
public:
    Parser(std::string_view in, std::size_t md) : in_(in), max_depth_(md) {}
    bool run(Json& out, std::string& e) {
        if (!val(out, 0)) { e = std::move(err_); return false; }
        ws(); if (pos_ != in_.size()) { e = "trailing chars"; return false; }
        return true;
    }
};
} // namespace
bool parse_json(std::string_view in, Json& out, std::string& e, std::size_t md) {
    out = Json{}; e.clear();
    if (in.find('\0') != std::string_view::npos) { e = "embedded nul"; return false; }
    Parser p(in, md); return p.run(out, e);
}
} // namespace coop::cli
