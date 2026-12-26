// Purpose: Zero-dependency RFC 8259 JSON DOM and canonical serializer
// Entry: Json, parse_json
// Layer: L4 todo_sync
// Thread: Caller confined
// Ownership: Value semantics, bounded parse depth
// License: GPL-3.0
#pragma once
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace coop::todo_sync::json {

class Json {
public:
    using Array = std::vector<Json>;
    using Object = std::map<std::string, Json>;
    using Storage = std::variant<std::nullptr_t, bool, std::int64_t, double, std::string, Array, Object>;

    Json() noexcept : data_(nullptr) {}
    Json(std::nullptr_t) noexcept : data_(nullptr) {}
    Json(bool v) noexcept : data_(v) {}
    Json(int v) noexcept : data_(static_cast<std::int64_t>(v)) {}
    Json(std::int64_t v) noexcept : data_(v) {}
    Json(std::uint64_t v) noexcept : data_(static_cast<std::int64_t>(v)) {}
    Json(double v) noexcept : data_(v) {}
    Json(const char* v) : data_(std::string(v ? v : "")) {}
    Json(std::string_view v) : data_(std::string(v)) {}
    Json(std::string v) noexcept : data_(std::move(v)) {}
    Json(Array v) noexcept : data_(std::move(v)) {}
    Json(Object v) noexcept : data_(std::move(v)) {}

    static Json array() { return Json(Array{}); }
    static Json object() { return Json(Object{}); }

    bool is_null() const noexcept { return std::holds_alternative<std::nullptr_t>(data_); }
    bool is_bool() const noexcept { return std::holds_alternative<bool>(data_); }
    bool is_int() const noexcept { return std::holds_alternative<std::int64_t>(data_); }
    bool is_double() const noexcept { return std::holds_alternative<double>(data_); }
    bool is_number() const noexcept { return is_int() || is_double(); }
    bool is_string() const noexcept { return std::holds_alternative<std::string>(data_); }
    bool is_array() const noexcept { return std::holds_alternative<Array>(data_); }
    bool is_object() const noexcept { return std::holds_alternative<Object>(data_); }

    bool as_bool(bool fallback = false) const noexcept {
        return is_bool() ? std::get<bool>(data_) : fallback;
    }
    std::int64_t as_int(std::int64_t fallback = 0) const noexcept {
        if (is_int()) return std::get<std::int64_t>(data_);
        if (is_double()) return static_cast<std::int64_t>(std::get<double>(data_));
        return fallback;
    }
    double as_double(double fallback = 0.0) const noexcept {
        if (is_double()) return std::get<double>(data_);
        if (is_int()) return static_cast<double>(std::get<std::int64_t>(data_));
        return fallback;
    }
    const std::string& as_string() const;
    std::string string_or(std::string_view fallback = {}) const;
    Array& as_array();
    const Array& as_array() const;
    Object& as_object();
    const Object& as_object() const;

    bool contains(const std::string& key) const noexcept;
    const Json* find(const std::string& key) const noexcept;
    Json* find(const std::string& key) noexcept;
    Json& operator[](const std::string& key);
    const Json& at_or_null(const std::string& key) const noexcept;
    void erase(const std::string& key) noexcept;

    std::string get_string(const std::string& key, std::string_view fallback = {}) const;
    bool get_bool(const std::string& key, bool fallback = false) const noexcept;
    std::int64_t get_int(const std::string& key, std::int64_t fallback = 0) const noexcept;

    void wipe_strings() noexcept;
    std::string dump(int indent = -1) const;
    bool operator==(const Json& other) const = default;

private:
    Storage data_;
};

bool parse_json(std::string_view input, Json& out, std::string& out_error, std::size_t max_depth = 64);
std::string escape_json_string(std::string_view s);

} // namespace coop::todo_sync::json
