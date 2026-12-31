#pragma once
// Purpose: Verify PNG replacement never widens file access or drops security metadata.
// Entry: test_png_security.
// Layer: L5 ui_host tests
// Thread: Test main only; no desktop or clipboard use.
// Ownership: All security mutations and streams are under the supplied test sandbox.
// License: GPL-3.0

#include "decoder_dispatch.h"
#include "decoder_wic.h"
#include "viewer_file_io.h"

#include <aclapi.h>
#include <sddl.h>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace coop::viewer::tests {

template<class Check>
void test_png_security(const std::filesystem::path& sandbox, Check&& check) {
    // Exercise the returned security descriptor in memory. GetSecurityInfo's
    // separate ppSacl output is not valid for LABEL/ATTRIBUTE/SCOPE-only queries.
    SECURITY_DESCRIPTOR ordinary{}, invalid{};
    const bool initialized = InitializeSecurityDescriptor(&ordinary, SECURITY_DESCRIPTOR_REVISION) != FALSE;
    check(initialized && png_policy_descriptor_is_empty(&ordinary),
          "PNG policy descriptor with absent SACL permits ordinary overwrite");
    ACL emptyAcl{};
    const bool emptyReady = initialized && InitializeAcl(&emptyAcl, sizeof(emptyAcl), ACL_REVISION) &&
        SetSecurityDescriptorSacl(&ordinary, TRUE, &emptyAcl, FALSE);
    check(emptyReady && png_policy_descriptor_is_empty(&ordinary),
          "PNG policy descriptor with empty present SACL permits ordinary overwrite");
    PSECURITY_DESCRIPTOR mandatory = nullptr;
    const bool mandatoryReady = ConvertStringSecurityDescriptorToSecurityDescriptorW(
        L"S:(ML;;NW;;;LW)", SDDL_REVISION_1, &mandatory, nullptr) != FALSE;
    check(mandatoryReady && !png_policy_descriptor_is_empty(mandatory),
          "PNG rejects mandatory policy ACE in returned descriptor despite absent separate ppSacl");
    if (mandatory) LocalFree(mandatory);
    check(!png_policy_descriptor_is_empty(nullptr) && !png_policy_descriptor_is_empty(&invalid),
          "PNG rejects absent or invalid returned policy descriptor");

    namespace fs = std::filesystem;
    const auto dir = sandbox / L"png_security";
    std::error_code ec;
    check(fs::create_directory(dir, ec), "PNG security fixture directory");
    if (ec || !fs::is_directory(dir)) return;
    const ImageFrame frame{1, 1, 0, {0, 0, 0, 255}};
    const std::vector<uint8_t> old{1, 2, 3, 4};
    const auto write = [](const fs::path& path, const std::vector<uint8_t>& bytes) {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        return static_cast<bool>(out);
    };
    const auto read = [](const fs::path& path) {
        std::ifstream in(path, std::ios::binary);
        return std::vector<uint8_t>(std::istreambuf_iterator<char>(in), {});
    };
    const auto dacl_text = [](const fs::path& path) {
        std::wstring name = path.wstring();
        PSECURITY_DESCRIPTOR sd = nullptr;
        LPWSTR text = nullptr;
        std::wstring result;
        if (GetNamedSecurityInfoW(name.data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION,
                nullptr, nullptr, nullptr, nullptr, &sd) == ERROR_SUCCESS &&
            ConvertSecurityDescriptorToStringSecurityDescriptorW(sd, SDDL_REVISION_1,
                DACL_SECURITY_INFORMATION, &text, nullptr))
            result = text;
        if (text) LocalFree(text);
        if (sd) LocalFree(sd);
        return result;
    };

    const auto restricted = dir / L"restricted.png";
    check(write(restricted, old), "PNG protected ACL fixture bytes");
    const auto inherited = dacl_text(restricted);
    std::wstring name = restricted.wstring();
    PSECURITY_DESCRIPTOR original = nullptr, custom = nullptr;
    PSID owner = nullptr;
    LPWSTR sid = nullptr;
    bool applied = false;
    if (GetNamedSecurityInfoW(name.data(), SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION,
            &owner, nullptr, nullptr, nullptr, &original) == ERROR_SUCCESS &&
        ConvertSidToStringSidW(owner, &sid)) {
        const std::wstring sddl = L"D:P(A;;FA;;;" + std::wstring(sid) + L")(A;;FA;;;SY)";
        if (ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1,
                &custom, nullptr)) {
            BOOL present = FALSE, defaulted = FALSE;
            PACL dacl = nullptr;
            if (GetSecurityDescriptorDacl(custom, &present, &dacl, &defaulted) && present && dacl) {
                applied = SetNamedSecurityInfoW(name.data(), SE_FILE_OBJECT,
                    DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
                    nullptr, nullptr, dacl, nullptr) == ERROR_SUCCESS;
            }
        }
    }
    if (sid) LocalFree(sid);
    if (original) LocalFree(original);
    if (custom) LocalFree(custom);
    const auto protectedDacl = dacl_text(restricted);
    const bool protectedFixture = applied && protectedDacl.starts_with(L"D:P") &&
                                  !inherited.empty() && protectedDacl != inherited;
    check(protectedFixture, "PNG fixture has explicit non-default protected DACL");
    if (protectedFixture) {
        const bool saved = save_frame_as_png(restricted.wstring(), frame);
        check(dacl_text(restricted) == protectedDacl &&
                  (saved ? decode_image_file(restricted.wstring()).ok() : read(restricted) == old),
              "PNG replacement preserves protected DACL or safely refuses without changing old bytes");
    }

    const auto streamed = dir / L"download.png";
    const auto ads = fs::path(streamed.wstring() + L":Zone.Identifier");
    const std::vector<uint8_t> marker{'Z','o','n','e'};
    const bool streamFixture = write(streamed, old) && write(ads, marker);
    check(streamFixture, "PNG Zone.Identifier ADS fixture");
    if (streamFixture) {
        check(!save_frame_as_png(streamed.wstring(), frame) && read(streamed) == old && read(ads) == marker,
              "PNG refuses unsupported ADS overwrite and preserves data and Zone.Identifier");
    }

    const auto hidden = dir / L"hidden.png";
    const bool hiddenFixture = write(hidden, old) &&
        SetFileAttributesW(hidden.c_str(), FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_ARCHIVE);
    check(hiddenFixture, "PNG non-default file attribute fixture");
    if (hiddenFixture) {
        check(!save_frame_as_png(hidden.wstring(), frame) && read(hidden) == old &&
                  (GetFileAttributesW(hidden.c_str()) & FILE_ATTRIBUTE_HIDDEN),
              "PNG refuses unsupported special attributes without losing original metadata");
    }
    check(!png_replaceable_attributes(FILE_ATTRIBUTE_ENCRYPTED | FILE_ATTRIBUTE_ARCHIVE) &&
              !png_replaceable_attributes(FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_ARCHIVE),
          "PNG encrypted/reparse targets fail closed before a plaintext temporary file is written");

    int writerCalls = 0;
    check(!save_png_with_writer(dir.wstring(), frame, [&](IStream*, const ImageFrame&, std::span<uint8_t>) {
        ++writerCalls;
        return true;
    }) && writerCalls == 0, "PNG rejects non-regular destination before invoking writer");
}

} // namespace coop::viewer::tests
