// Purpose: Windows CNG (BCrypt) AES-256-GCM, PBKDF2, SHA-256, HMAC, and DPAPI helpers
// Entry: coop::todo_sync::crypto
// Layer: L4 todo_sync
// Thread: Thread-safe (stateless system crypto calls)
// Ownership: RAII algorithm/key/hash/DPAPI buffers with SecureZeroMemory
// License: GPL-3.0
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace coop::todo_sync::crypto {

inline constexpr std::uint32_t kPbkdf2Iterations = 100000u;
inline constexpr std::size_t kMaxBackupPayloadBytes = 64u * 1024u * 1024u;
inline constexpr std::size_t kMaxBackupWireBytes = 96u * 1024u * 1024u;
inline constexpr std::string_view kDpapiV1Prefix = "dpapi:v1:";
inline constexpr std::string_view kAppSecretDpapiPrefix = "dpapi:";
inline constexpr std::string_view kBackupEnvelopeFormat = "cooptools-backup-envelope";
inline constexpr int kBackupSchemaVersion = 2;

std::string base64_encode(const std::uint8_t* data, std::size_t len);
bool base64_decode(std::string_view input, std::vector<std::uint8_t>& out_bytes);

std::string sha256_hex(const std::uint8_t* data, std::size_t len);
std::string sha256_hex(std::string_view text);
std::vector<std::uint8_t> hmac_sha256_raw(
    const std::uint8_t* key, std::size_t key_len,
    const std::uint8_t* data, std::size_t data_len);
std::string hmac_sha256_hex(
    const std::uint8_t* key, std::size_t key_len,
    const std::uint8_t* data, std::size_t data_len);

bool random_bytes(std::uint8_t* out, std::size_t len) noexcept;
bool constant_time_equal(std::string_view a, std::string_view b) noexcept;

bool dpapi_protect_utf8(std::string_view plaintext, std::string& out_protected);
bool dpapi_unprotect_utf8(std::string_view protected_value, std::string& out_plaintext);

bool protect_app_secret_dpapi(std::string_view plain_secret, std::string& out_stored);
bool unprotect_app_secret_dpapi(std::string_view stored_secret, std::string& out_plain);

bool encrypt_envelope(
    std::string_view plaintext_utf8,
    std::string_view passphrase_utf8,
    std::string& out_envelope_json,
    std::string& out_error);

bool decrypt_envelope(
    std::string_view envelope_json,
    std::string_view passphrase_utf8,
    std::string& out_plaintext_utf8,
    std::string& out_error);

} // namespace coop::todo_sync::crypto
