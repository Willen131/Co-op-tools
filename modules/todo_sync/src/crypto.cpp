// Purpose: Windows CNG (BCrypt) AES-256-GCM, PBKDF2, SHA-256, HMAC, and DPAPI helpers
// Entry: coop::todo_sync::crypto
// Layer: L4 todo_sync
// Thread: Thread-safe (stateless system crypto calls)
// Ownership: RAII algorithm/key/hash/DPAPI buffers with SecureZeroMemory
// License: GPL-3.0
#include "crypto.h"
#include "json.h"
#include <windows.h>
#include <bcrypt.h>
#include <wincrypt.h>
#include <array>
#include <cstring>
#include <utility>

namespace coop::todo_sync::crypto {
namespace {
constexpr char kHexLower[] = "0123456789abcdef";

struct AlgHandle {
    BCRYPT_ALG_HANDLE h{};
    AlgHandle() = default;
    ~AlgHandle() { if (h) BCryptCloseAlgorithmProvider(h, 0); }
    AlgHandle(const AlgHandle&) = delete;
    AlgHandle& operator=(const AlgHandle&) = delete;
};
struct HashHandle {
    BCRYPT_HASH_HANDLE h{};
    HashHandle() = default;
    ~HashHandle() { if (h) BCryptDestroyHash(h); }
    HashHandle(const HashHandle&) = delete;
    HashHandle& operator=(const HashHandle&) = delete;
};
struct KeyHandle {
    BCRYPT_KEY_HANDLE h{};
    KeyHandle() = default;
    ~KeyHandle() { if (h) BCryptDestroyKey(h); }
    KeyHandle(const KeyHandle&) = delete;
    KeyHandle& operator=(const KeyHandle&) = delete;
};
struct DpapiBlob {
    DATA_BLOB blob{};
    DpapiBlob() = default;
    ~DpapiBlob() {
        if (blob.pbData) {
            SecureZeroMemory(blob.pbData, blob.cbData);
            LocalFree(blob.pbData);
        }
    }
    DpapiBlob(const DpapiBlob&) = delete;
    DpapiBlob& operator=(const DpapiBlob&) = delete;
};
template<std::size_t N>
struct SecretArray {
    std::array<std::uint8_t, N> data{};
    ~SecretArray() { SecureZeroMemory(data.data(), data.size()); }
};

std::string to_hex_lower(const std::uint8_t* data, std::size_t len) {
    std::string out(len * 2u, '\0');
    for (std::size_t i = 0; i < len; ++i) {
        out[i * 2u] = kHexLower[(data[i] >> 4u) & 0x0Fu];
        out[i * 2u + 1u] = kHexLower[data[i] & 0x0Fu];
    }
    return out;
}

bool derive_key_pbkdf2(
    std::string_view passphrase,
    const std::uint8_t* salt, std::size_t salt_len,
    std::uint32_t iterations,
    std::uint8_t* out_key, std::size_t out_key_len) noexcept {
    AlgHandle alg;
    if (!BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(
            &alg.h, BCRYPT_SHA256_ALGORITHM, nullptr, BCRYPT_ALG_HANDLE_HMAC_FLAG)))
        return false;
    return BCRYPT_SUCCESS(BCryptDeriveKeyPBKDF2(
        alg.h,
        reinterpret_cast<PUCHAR>(const_cast<char*>(passphrase.data())),
        static_cast<ULONG>(passphrase.size()),
        const_cast<PUCHAR>(salt),
        static_cast<ULONG>(salt_len),
        static_cast<ULONGLONG>(iterations),
        out_key,
        static_cast<ULONG>(out_key_len),
        0));
}

bool init_aes_gcm(AlgHandle& alg, KeyHandle& key, std::uint8_t* raw_key, std::size_t raw_key_len) noexcept {
    if (!BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&alg.h, BCRYPT_AES_ALGORITHM, nullptr, 0))) return false;
    const auto mode_bytes = static_cast<ULONG>((std::wcslen(BCRYPT_CHAIN_MODE_GCM) + 1u) * sizeof(wchar_t));
    if (!BCRYPT_SUCCESS(BCryptSetProperty(
            alg.h, BCRYPT_CHAINING_MODE,
            reinterpret_cast<PUCHAR>(const_cast<wchar_t*>(BCRYPT_CHAIN_MODE_GCM)), mode_bytes, 0)))
        return false;
    return BCRYPT_SUCCESS(BCryptGenerateSymmetricKey(
        alg.h, &key.h, nullptr, 0, raw_key, static_cast<ULONG>(raw_key_len), 0));
}
} // namespace

std::string base64_encode(const std::uint8_t* data, std::size_t len) {
    if (!data || len == 0) return {};
    static constexpr char kTable[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((len + 2u) / 3u) * 4u);
    std::size_t i = 0;
    while (i + 2u < len) {
        const std::uint32_t v = (static_cast<std::uint32_t>(data[i]) << 16u) |
                                (static_cast<std::uint32_t>(data[i + 1u]) << 8u) |
                                static_cast<std::uint32_t>(data[i + 2u]);
        out.push_back(kTable[(v >> 18u) & 0x3Fu]);
        out.push_back(kTable[(v >> 12u) & 0x3Fu]);
        out.push_back(kTable[(v >> 6u) & 0x3Fu]);
        out.push_back(kTable[v & 0x3Fu]);
        i += 3u;
    }
    if (i < len) {
        const std::uint32_t b0 = data[i];
        const std::uint32_t b1 = (i + 1u < len) ? data[i + 1u] : 0u;
        out.push_back(kTable[(b0 >> 2u) & 0x3Fu]);
        out.push_back(kTable[((b0 & 0x03u) << 4u) | ((b1 >> 4u) & 0x0Fu)]);
        out.push_back((i + 1u < len) ? kTable[(b1 & 0x0Fu) << 2u] : '=');
        out.push_back('=');
    }
    return out;
}

bool base64_decode(std::string_view input, std::vector<std::uint8_t>& out_bytes) {
    out_bytes.clear();
    if (input.empty()) return true;
    static const auto kTable = []() {
        std::array<std::int8_t, 256> t{};
        t.fill(-1);
        for (int i = 'A'; i <= 'Z'; ++i) t[static_cast<std::size_t>(i)] = static_cast<std::int8_t>(i - 'A');
        for (int i = 'a'; i <= 'z'; ++i) t[static_cast<std::size_t>(i)] = static_cast<std::int8_t>(26 + i - 'a');
        for (int i = '0'; i <= '9'; ++i) t[static_cast<std::size_t>(i)] = static_cast<std::int8_t>(52 + i - '0');
        t[static_cast<std::size_t>('+')] = 62;
        t[static_cast<std::size_t>('/')] = 63;
        return t;
    }();
    std::uint32_t buf = 0;
    int bits = 0;
    bool seen_pad = false;
    out_bytes.reserve((input.size() * 3u) / 4u);
    for (unsigned char ch : input) {
        if (ch == ' ' || ch == '\r' || ch == '\n' || ch == '\t') continue;
        if (ch == '=') { seen_pad = true; continue; }
        if (seen_pad) { out_bytes.clear(); return false; }
        const std::int8_t val = kTable[ch];
        if (val < 0) { out_bytes.clear(); return false; }
        buf = (buf << 6u) | static_cast<std::uint32_t>(val);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out_bytes.push_back(static_cast<std::uint8_t>((buf >> static_cast<std::uint32_t>(bits)) & 0xFFu));
        }
    }
    return true;
}

std::string sha256_hex(const std::uint8_t* data, std::size_t len) {
    AlgHandle alg;
    HashHandle hash;
    std::array<std::uint8_t, 32> digest{};
    if (!BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&alg.h, BCRYPT_SHA256_ALGORITHM, nullptr, 0))) return {};
    if (!BCRYPT_SUCCESS(BCryptCreateHash(alg.h, &hash.h, nullptr, 0, nullptr, 0, 0))) return {};
    if (len > 0 && !BCRYPT_SUCCESS(BCryptHashData(
            hash.h, const_cast<PUCHAR>(data), static_cast<ULONG>(len), 0))) return {};
    if (!BCRYPT_SUCCESS(BCryptFinishHash(hash.h, digest.data(), static_cast<ULONG>(digest.size()), 0))) return {};
    return to_hex_lower(digest.data(), digest.size());
}

std::string sha256_hex(std::string_view text) {
    return sha256_hex(reinterpret_cast<const std::uint8_t*>(text.data()), text.size());
}

std::vector<std::uint8_t> hmac_sha256_raw(
    const std::uint8_t* key, std::size_t key_len,
    const std::uint8_t* data, std::size_t data_len) {
    AlgHandle alg;
    HashHandle hash;
    std::vector<std::uint8_t> digest(32, 0);
    if (!BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(
            &alg.h, BCRYPT_SHA256_ALGORITHM, nullptr, BCRYPT_ALG_HANDLE_HMAC_FLAG))) return {};
    if (!BCRYPT_SUCCESS(BCryptCreateHash(
            alg.h, &hash.h, nullptr, 0, const_cast<PUCHAR>(key), static_cast<ULONG>(key_len), 0))) return {};
    if (data_len > 0 && !BCRYPT_SUCCESS(BCryptHashData(
            hash.h, const_cast<PUCHAR>(data), static_cast<ULONG>(data_len), 0))) return {};
    if (!BCRYPT_SUCCESS(BCryptFinishHash(hash.h, digest.data(), static_cast<ULONG>(digest.size()), 0))) return {};
    return digest;
}

std::string hmac_sha256_hex(
    const std::uint8_t* key, std::size_t key_len,
    const std::uint8_t* data, std::size_t data_len) {
    const auto raw = hmac_sha256_raw(key, key_len, data, data_len);
    return raw.empty() ? std::string{} : to_hex_lower(raw.data(), raw.size());
}

bool random_bytes(std::uint8_t* out, std::size_t len) noexcept {
    if (!out || len == 0) return false;
    return BCRYPT_SUCCESS(BCryptGenRandom(nullptr, out, static_cast<ULONG>(len), BCRYPT_USE_SYSTEM_PREFERRED_RNG));
}

bool constant_time_equal(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) return false;
    unsigned char diff = 0;
    for (std::size_t i = 0; i < a.size(); ++i)
        diff |= static_cast<unsigned char>(a[i] ^ b[i]);
    return diff == 0;
}

bool dpapi_protect_utf8(std::string_view plaintext, std::string& out_protected) {
    out_protected.clear();
    if (plaintext.empty()) return true;
    DATA_BLOB in{};
    in.pbData = reinterpret_cast<BYTE*>(const_cast<char*>(plaintext.data()));
    in.cbData = static_cast<DWORD>(plaintext.size());
    DpapiBlob out;
    if (!CryptProtectData(&in, L"CoopToolsBackupCredential", nullptr, nullptr, nullptr,
                          CRYPTPROTECT_UI_FORBIDDEN, &out.blob)) return false;
    out_protected.assign(kDpapiV1Prefix);
    out_protected.append(base64_encode(out.blob.pbData, out.blob.cbData));
    return true;
}

bool dpapi_unprotect_utf8(std::string_view protected_value, std::string& out_plaintext) {
    out_plaintext.clear();
    if (protected_value.empty()) return true;
    if (!protected_value.starts_with(kDpapiV1Prefix)) return false;
    std::vector<std::uint8_t> raw;
    if (!base64_decode(protected_value.substr(kDpapiV1Prefix.size()), raw) || raw.empty()) return false;
    DATA_BLOB in{static_cast<DWORD>(raw.size()), raw.data()};
    DpapiBlob out;
    if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr,
                            CRYPTPROTECT_UI_FORBIDDEN, &out.blob)) return false;
    out_plaintext.assign(reinterpret_cast<const char*>(out.blob.pbData), out.blob.cbData);
    return true;
}

bool protect_app_secret_dpapi(std::string_view plain_secret, std::string& out_stored) {
    out_stored.clear();
    if (plain_secret.empty()) return true;
    if (plain_secret.starts_with(kAppSecretDpapiPrefix)) { out_stored.assign(plain_secret); return true; }
    DATA_BLOB in{};
    in.pbData = reinterpret_cast<BYTE*>(const_cast<char*>(plain_secret.data()));
    in.cbData = static_cast<DWORD>(plain_secret.size());
    DpapiBlob out;
    if (!CryptProtectData(&in, L"CoopTools.AppSecret", nullptr, nullptr, nullptr,
                          CRYPTPROTECT_UI_FORBIDDEN, &out.blob)) return false;
    out_stored.assign(kAppSecretDpapiPrefix);
    out_stored.append(base64_encode(out.blob.pbData, out.blob.cbData));
    return true;
}

bool unprotect_app_secret_dpapi(std::string_view stored_secret, std::string& out_plain) {
    out_plain.clear();
    if (stored_secret.empty()) return true;
    if (stored_secret.starts_with(kDpapiV1Prefix)) return dpapi_unprotect_utf8(stored_secret, out_plain);
    if (!stored_secret.starts_with(kAppSecretDpapiPrefix)) return false;
    std::vector<std::uint8_t> raw;
    if (!base64_decode(stored_secret.substr(kAppSecretDpapiPrefix.size()), raw) || raw.empty()) return false;
    DATA_BLOB in{static_cast<DWORD>(raw.size()), raw.data()};
    DpapiBlob out;
    if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr,
                            CRYPTPROTECT_UI_FORBIDDEN, &out.blob)) return false;
    out_plain.assign(reinterpret_cast<const char*>(out.blob.pbData), out.blob.cbData);
    return true;
}

bool encrypt_envelope(
    std::string_view plaintext_utf8,
    std::string_view passphrase_utf8,
    std::string& out_envelope_json,
    std::string& out_error) {
    out_envelope_json.clear();
    out_error.clear();
    if (passphrase_utf8.empty()) { out_error = "empty_passphrase"; return false; }
    if (plaintext_utf8.size() > kMaxBackupPayloadBytes) { out_error = "payload_too_large"; return false; }

    std::array<std::uint8_t, 16> salt{};
    std::array<std::uint8_t, 12> nonce{};
    SecretArray<32> key{};
    std::array<std::uint8_t, 16> tag{};
    if (!random_bytes(salt.data(), salt.size()) || !random_bytes(nonce.data(), nonce.size())) {
        out_error = "rng_failed";
        return false;
    }
    if (!derive_key_pbkdf2(passphrase_utf8, salt.data(), salt.size(), kPbkdf2Iterations,
                           key.data.data(), key.data.size())) {
        out_error = "kdf_failed";
        return false;
    }
    AlgHandle alg;
    KeyHandle hkey;
    if (!init_aes_gcm(alg, hkey, key.data.data(), key.data.size())) {
        out_error = "aes_init_failed";
        return false;
    }
    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO auth{};
    BCRYPT_INIT_AUTH_MODE_INFO(auth);
    auth.pbNonce = nonce.data();
    auth.cbNonce = static_cast<ULONG>(nonce.size());
    auth.pbTag = tag.data();
    auth.cbTag = static_cast<ULONG>(tag.size());
    std::vector<std::uint8_t> cipher(plaintext_utf8.size());
    ULONG out_len = 0;
    const NTSTATUS st = BCryptEncrypt(
        hkey.h,
        plaintext_utf8.empty() ? nullptr : reinterpret_cast<PUCHAR>(const_cast<char*>(plaintext_utf8.data())),
        static_cast<ULONG>(plaintext_utf8.size()),
        &auth, nullptr, 0,
        cipher.empty() ? nullptr : cipher.data(),
        static_cast<ULONG>(cipher.size()),
        &out_len, 0);
    if (!BCRYPT_SUCCESS(st)) { out_error = "aes_encrypt_failed"; return false; }
    cipher.resize(out_len);

    json::Json env = json::Json::object();
    env["format"] = std::string(kBackupEnvelopeFormat);
    env["schemaVersion"] = kBackupSchemaVersion;
    env["encrypted"] = true;
    env["cipher"] = "aes-256-gcm";
    env["kdf"] = "pbkdf2-hmac-sha256";
    env["iterations"] = static_cast<std::int64_t>(kPbkdf2Iterations);
    env["salt"] = base64_encode(salt.data(), salt.size());
    env["nonce"] = base64_encode(nonce.data(), nonce.size());
    env["tag"] = base64_encode(tag.data(), tag.size());
    env["ciphertext"] = base64_encode(cipher.data(), cipher.size());
    out_envelope_json = env.dump();
    return true;
}

bool decrypt_envelope(
    std::string_view envelope_json,
    std::string_view passphrase_utf8,
    std::string& out_plaintext_utf8,
    std::string& out_error) {
    out_plaintext_utf8.clear();
    out_error.clear();
    if (passphrase_utf8.empty()) { out_error = "passphrase_required"; return false; }
    if (envelope_json.size() > kMaxBackupWireBytes) { out_error = "payload_too_large"; return false; }
    json::Json env;
    std::string parse_err;
    if (!json::parse_json(envelope_json, env, parse_err)) { out_error = "invalid_envelope_json"; return false; }
    if (!env.is_object() || !env.get_bool("encrypted", false)) { out_error = "not_encrypted_envelope"; return false; }
    if (const auto* cipher = env.find("cipher"); cipher && (!cipher->is_string() || cipher->as_string() != "aes-256-gcm")) {
        out_error = "unsupported_cipher"; return false;
    }
    if (const auto* kdf = env.find("kdf"); kdf && (!kdf->is_string() || kdf->as_string() != "pbkdf2-hmac-sha256")) {
        out_error = "unsupported_kdf"; return false;
    }
    const auto iters = env.get_int("iterations", static_cast<std::int64_t>(kPbkdf2Iterations));
    if (iters < 10000 || iters > 2000000) { out_error = "invalid_kdf_iterations"; return false; }
    std::vector<std::uint8_t> salt, nonce, tag, ciphertext;
    if (!base64_decode(env.get_string("salt"), salt) || salt.size() < 8u ||
        !base64_decode(env.get_string("nonce"), nonce) || nonce.size() != 12u ||
        !base64_decode(env.get_string("tag"), tag) || tag.size() != 16u ||
        !base64_decode(env.get_string("ciphertext"), ciphertext)) {
        out_error = "corrupted_envelope_fields";
        return false;
    }
    if (ciphertext.size() > kMaxBackupPayloadBytes) {
        out_error = "payload_too_large";
        return false;
    }
    SecretArray<32> key{};
    if (!derive_key_pbkdf2(passphrase_utf8, salt.data(), salt.size(),
                           static_cast<std::uint32_t>(iters), key.data.data(), key.data.size())) {
        out_error = "kdf_failed";
        return false;
    }
    AlgHandle alg;
    KeyHandle hkey;
    if (!init_aes_gcm(alg, hkey, key.data.data(), key.data.size())) {
        out_error = "aes_init_failed";
        return false;
    }
    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO auth{};
    BCRYPT_INIT_AUTH_MODE_INFO(auth);
    auth.pbNonce = nonce.data();
    auth.cbNonce = static_cast<ULONG>(nonce.size());
    auth.pbTag = tag.data();
    auth.cbTag = static_cast<ULONG>(tag.size());
    std::vector<std::uint8_t> plain(ciphertext.size());
    ULONG out_len = 0;
    const NTSTATUS st = BCryptDecrypt(
        hkey.h,
        ciphertext.empty() ? nullptr : ciphertext.data(),
        static_cast<ULONG>(ciphertext.size()),
        &auth, nullptr, 0,
        plain.empty() ? nullptr : plain.data(),
        static_cast<ULONG>(plain.size()),
        &out_len, 0);
    if (!BCRYPT_SUCCESS(st)) {
        if (!plain.empty()) SecureZeroMemory(plain.data(), plain.size());
        out_error = "decrypt_auth_failed";
        return false;
    }
    out_plaintext_utf8.assign(reinterpret_cast<const char*>(plain.data()), out_len);
    if (!plain.empty()) SecureZeroMemory(plain.data(), plain.size());
    return true;
}

} // namespace coop::todo_sync::crypto
