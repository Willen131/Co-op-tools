// Purpose: Event-driven settings reload and atomic effective key publication
// Entry: SettingsWatch, setting_bytes, publish_shortcuts
// Layer: L5
// Thread: UI pump waits directly on the overlapped directory event
// Ownership: Keep the notification buffer alive until cancellation completes
// License: GPL-3.0
#include "host.h"
#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <format>

namespace coop::host {
SettingsWatch::~SettingsWatch() { stop(); }

void SettingsWatch::stop() noexcept {
    if (pending_) {
        CancelIoEx(directory_.get(), &operation_);
        DWORD ignored{};
        GetOverlappedResult(directory_.get(), &operation_, &ignored, TRUE);
        pending_ = false;
    }
    directory_.reset();
}

bool SettingsWatch::arm() noexcept {
    operation_ = {};
    operation_.hEvent = changed_.get();
    ResetEvent(changed_.get());
    pending_ = ReadDirectoryChangesW(directory_.get(), buffer_.data(),
        static_cast<DWORD>(buffer_.size()), FALSE, FILE_NOTIFY_CHANGE_FILE_NAME |
        FILE_NOTIFY_CHANGE_LAST_WRITE, nullptr, &operation_, nullptr) != FALSE;
    return pending_;
}

bool SettingsWatch::start(const fs::path& data) {
    if (pending_) return false;
    directory_.reset(CreateFileW(data.c_str(), FILE_LIST_DIRECTORY,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr));
    if (!directory_ || !arm()) {
        directory_.reset();
        return false;
    }
    return true;
}

unsigned SettingsWatch::consume() noexcept {
    DWORD bytes{};
    if (!pending_ || WaitForSingleObject(changed_.get(), 0) != WAIT_OBJECT_0) return 0;
    const bool ok = GetOverlappedResult(directory_.get(), &operation_, &bytes, FALSE) != FALSE;
    // An overflow loses names. Re-sample all settings in that case.
    unsigned changed = ok && bytes ? 0u : all_settings;
    if (ok && bytes) {
        constexpr DWORD headerBytes = static_cast<DWORD>(offsetof(FILE_NOTIFY_INFORMATION, FileName));
        for (DWORD offset = 0; offset + headerBytes <= bytes;) {
            auto& entry = *reinterpret_cast<const FILE_NOTIFY_INFORMATION*>(buffer_.data() + offset);
            const DWORD available = bytes - offset - headerBytes;
            if (entry.FileNameLength <= available) {
                auto matches = [&](const wchar_t* name) {
                    return CompareStringOrdinal(entry.FileName,
                                                static_cast<int>(entry.FileNameLength / sizeof(wchar_t)),
                                                name, -1, TRUE) == CSTR_EQUAL;
                };
                if (matches(L"hotkeys.ini")) changed |= shortcuts;
                if (matches(L"appearance.txt")) changed |= appearance;
                if (matches(L"runtime_settings.json")) changed |= runtime;
            }
            if (!entry.NextEntryOffset || entry.NextEntryOffset > bytes - offset) break;
            offset += entry.NextEntryOffset;
        }
    }
    arm();
    return changed;
}

std::optional<std::string> setting_bytes(const fs::path& file, DWORD limit) {
    UniqueHandle input(CreateFileW(file.c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (!input) {
        if (GetLastError() == ERROR_FILE_NOT_FOUND) return std::string{};
        return {};
    }
    BY_HANDLE_FILE_INFORMATION info{};
    if (GetFileType(input.get()) != FILE_TYPE_DISK ||
        !GetFileInformationByHandle(input.get(), &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) return {};
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(input.get(), &size) || size.QuadPart < 0 || size.QuadPart > limit) return {};
    std::string bytes(static_cast<size_t>(size.QuadPart), '\0');
    size_t total = 0;
    while (total < bytes.size()) {
        DWORD got{};
        const DWORD chunk = static_cast<DWORD>(bytes.size() - total);
        if (!ReadFile(input.get(), bytes.data() + total, chunk, &got, nullptr) || !got) return {};
        total += got;
    }
    return bytes;
}

std::optional<RuntimeSettings> RuntimeSettings::parse(std::string_view bytes) noexcept try {
    using namespace winrt::Windows::Data::Json;
    RuntimeSettings result;
    if (bytes.starts_with("\xef\xbb\xbf")) bytes.remove_prefix(3);
    if (bytes.empty() || bytes.find('\0') != bytes.npos) return {};
    const auto obj = JsonObject::Parse(winrt::to_hstring(bytes));
    auto integer = [&](const wchar_t* key, unsigned& value, unsigned min, unsigned max) {
        if (!obj.HasKey(key)) return true;
        const auto number = obj.GetNamedNumber(key);
        if (number < min || number > max || std::floor(number) != number) return false;
        value = static_cast<unsigned>(number);
        return true;
    };
    if (!integer(L"dimmer_percent", result.dimmer, 5, 95) ||
        !integer(L"awake_minutes", result.minutes, 1, 1440)) return {};
    if (obj.HasKey(L"port_confirm_kill"))
        result.confirmKill = obj.GetNamedBoolean(L"port_confirm_kill");
    if (obj.HasKey(L"clean_paste_strip_utm"))
        result.stripUtm = obj.GetNamedBoolean(L"clean_paste_strip_utm");
    if (obj.HasKey(L"color_picker_format")) {
        result.format = winrt::to_string(obj.GetNamedString(L"color_picker_format"));
        if (result.format != "hex" && result.format != "rgb" &&
            result.format != "hsl" && result.format != "oklch") return {};
    }
    const auto percentage = [&](const wchar_t* key, float& target) {
        if (!obj.HasKey(key)) return true;
        const auto value = obj.GetNamedValue(key);
        if (value.ValueType() != JsonValueType::Number) return false;
        const double n = value.GetNumber();
        if (!std::isfinite(n)) return false;
        target = static_cast<float>(std::clamp(n, 0.0, 100.0));
        return true;
    };
    if (!percentage(L"keycast_custom_x", result.keycastCustomX) ||
        !percentage(L"keycast_custom_y", result.keycastCustomY) ||
        !integer(L"keycast_font_size", result.keycastFontSize, 14, 64) ||
        !integer(L"keycast_opacity", result.keycastOpacity, 20, 100) ||
        !integer(L"keycast_duration", result.keycastDuration, 600, 10000) ||
        !integer(L"keycast_merge_timeout", result.keycastMergeTimeout, 200, 5000)) return {};
    if (obj.HasKey(L"keycast_merge_keys"))
        result.keycastMergeKeys = obj.GetNamedBoolean(L"keycast_merge_keys");
    if (obj.HasKey(L"keycast_bypass_fullscreen"))
        result.keycastBypassFullscreen = obj.GetNamedBoolean(L"keycast_bypass_fullscreen");
    if (obj.HasKey(L"keycast_position")) {
        const IJsonValue value = obj.GetNamedValue(L"keycast_position");
        if (value.ValueType() == JsonValueType::Number) {
            constexpr const char* legacy[]{"bottom_center", "bottom_left", "bottom_right"};
            const double n = value.GetNumber();
            if (!std::isfinite(n) || n < 0 || n > 2 || std::floor(n) != n) return {};
            result.keycastPosition = legacy[static_cast<unsigned>(n)];
        } else if (value.ValueType() == JsonValueType::String) {
            constexpr std::array<std::string_view, 7> positions{
                "top_left", "top_center", "top_right", "bottom_left", "bottom_center", "bottom_right", "custom"};
            result.keycastPosition = winrt::to_string(value.GetString());
            if (std::ranges::find(positions, result.keycastPosition) == positions.end()) return {};
        } else return {};
    }
    if (obj.HasKey(L"keycast_filter_mode")) {
        const IJsonValue value = obj.GetNamedValue(L"keycast_filter_mode");
        if (value.ValueType() != JsonValueType::String) return {};
        constexpr std::array<std::string_view, 4> modes{
            "shortcuts_and_confirm", "all_keys", "shortcuts_only", "with_single_modifiers"};
        auto mode = winrt::to_string(value.GetString());
        if (mode == "smart_shortcuts") mode = "shortcuts_and_confirm";
        if (std::ranges::find(modes, mode) == modes.end()) return {};
        result.keycastFilterMode = std::move(mode);
    } else if (obj.HasKey(L"keycast_shortcuts_only")) {
        const IJsonValue value = obj.GetNamedValue(L"keycast_shortcuts_only");
        if (value.ValueType() != JsonValueType::Boolean) return {};
        result.keycastFilterMode = value.GetBoolean() ? "shortcuts_and_confirm" : "all_keys";
    }
    if (obj.HasKey(L"enabled_tools")) {
        for (const auto& pair : obj.GetNamedObject(L"enabled_tools"))
            result.enabled.emplace(winrt::to_string(pair.Key()), pair.Value().GetBoolean());
    }
    return result;
} catch (...) { return {}; }

bool RuntimeSettings::allows(std::string_view name) const {
    const auto it = enabled.find(name);
    if (it != enabled.end()) return it->second;
    return name != "spotlight" && name != "keycast" && name != "keyboard_remap" &&
           name != "awake_night_dimmer";
}

Status RuntimeSettings::dispatch(CommandBus& bus, Summon cmd) noexcept try {
    // Keep owned payloads alive even if a module pumps a nested settings change.
    std::string payload;
    if (cmd.tool == ToolId::ColorPicker && (cmd.payload.empty() || cmd.payload == "pick")) {
        payload = format;
        cmd.payload = payload;
    } else if (cmd.tool == ToolId::AudioCleanPaste && cmd.payload == "paste" && !stripUtm) {
        cmd.payload = "paste plain";
    } else if (cmd.tool == ToolId::AwakeNightDimmer &&
               (cmd.payload.empty() || cmd.payload == "awake" || cmd.payload == "dim")) {
        const bool dim = cmd.payload == "dim";
        const auto active = bus.Dispatch(Summon{cmd.tool, dim ? "status dim" : "status awake"});
        if (active == Status::Unsupported) {
            payload = dim ? "dim " + std::to_string(dimmer) : "awake " + std::to_string(minutes);
            cmd.payload = payload;
        } else if (active != Status::Ok) return active;
    }
    const auto status = bus.Dispatch(cmd);
    if (status == Status::Ok && cmd.tool == ToolId::AwakeNightDimmer) {
        if (cmd.payload.starts_with("bind ")) processBound = true;
        else if (cmd.payload.empty() || cmd.payload == "awake" || cmd.payload.starts_with("awake ") ||
                 cmd.payload == "sleep" || cmd.payload == "off") processBound = false;
    }
    return status;
} catch (...) { return Status::Failed; }

Status RuntimeSettings::update(CommandBus& bus, RuntimeSettings next) {
    constexpr auto power = ToolId::AwakeNightDimmer;
    // Record acknowledged live changes before a later preference dispatch can fail.
    auto change = [&](unsigned& applied, unsigned wanted, std::string_view query, const char* prefix) {
        if (applied == wanted || !bus.Contains(power)) return Status::Ok;
        const auto state = bus.Dispatch(Summon{power, query});
        if (state == Status::Unsupported) return Status::Ok;
        if (state != Status::Ok) return state;
        const auto value = prefix + std::to_string(wanted);
        const auto result = bus.Dispatch(Summon{power, value});
        if (result == Status::Ok) applied = wanted;
        return result == Status::Unsupported ? Status::Failed : result;
    };
    auto status = change(dimmer, next.dimmer, "status dim", "dim ");
    if (status != Status::Ok) return status;
    // A preference edit must not turn a process-bound request into a timed one.
    next.processBound = processBound;
    if (!processBound) {
        status = change(minutes, next.minutes, "status awake", "awake ");
        if (status != Status::Ok) return status;
    }
    if (confirmKill != next.confirmKill && bus.Contains(ToolId::PortProcessKiller)) {
        status = bus.Dispatch(Summon{ToolId::PortProcessKiller,
            next.confirmKill ? "settings port_confirm_kill true" : "settings port_confirm_kill false"});
        if (status == Status::Busy) return status;
        if (status == Status::Ok) {
            confirmKill = next.confirmKill;
        } else {
            // Older inspectors always require confirmation. Keep the actual
            // value and report the unsupported preference to the caller.
            status = next.confirmKill ? Status::Ok : Status::Unsupported;
            next.confirmKill = true;
        }
    }
    // The initial runtime reload and subsequent directory notifications share one transition.
    constexpr Summon residents[]{
        {ToolId::Clipboard, "start"}, {ToolId::TextExpander, "start"},
        {ToolId::MouseGesture, "on"}, {ToolId::SnapZones, "on"},
        {ToolId::AltTab, "on"}, {ToolId::KeyboardRemap, "on"}, {ToolId::Keycast, "show"}};
    if (bus.Contains(ToolId::Keycast)) {
        const bool replay = !residentsStarted || keycastNeedsReplay;
        auto send = [&](const std::string& payload) {
            return bus.Dispatch(Summon{ToolId::Keycast, payload}) == Status::Ok;
        };
        // Partial delivery requires a full replay even if the file is reverted.
        keycastNeedsReplay = true;
        if ((replay || next.keycastFilterMode != keycastFilterMode) && !send("mode " + next.keycastFilterMode))
            return Status::Failed;
        if ((replay || next.keycastPosition != keycastPosition) && !send("pos " + next.keycastPosition))
            return Status::Failed;
        if ((replay || next.keycastCustomX != keycastCustomX || next.keycastCustomY != keycastCustomY) &&
            !send(std::format("custom_pos {} {}", next.keycastCustomX, next.keycastCustomY))) return Status::Failed;
        if ((replay || next.keycastFontSize != keycastFontSize) &&
            !send("font " + std::to_string(next.keycastFontSize))) return Status::Failed;
        if ((replay || next.keycastOpacity != keycastOpacity) &&
            !send("opacity " + std::to_string(next.keycastOpacity))) return Status::Failed;
        if ((replay || next.keycastDuration != keycastDuration) &&
            !send("duration " + std::to_string(next.keycastDuration))) return Status::Failed;
        if ((replay || next.keycastMergeKeys != keycastMergeKeys) &&
            !send(next.keycastMergeKeys ? "merge on" : "merge off")) return Status::Failed;
        if ((replay || next.keycastMergeTimeout != keycastMergeTimeout) &&
            !send("merge_timeout " + std::to_string(next.keycastMergeTimeout))) return Status::Failed;
        if ((replay || next.keycastBypassFullscreen != keycastBypassFullscreen) &&
            !send(next.keycastBypassFullscreen ? "fullscreen_bypass on" : "fullscreen_bypass off"))
            return Status::Failed;
        next.keycastNeedsReplay = false;
    }
    next.residentsStarted = true;
    for (const auto& tool : kTools) {
        if (!bus.Contains(tool.id)) continue;
        const bool wanted = next.allows(tool.key);
        if (residentsStarted && wanted == allows(tool.key)) continue;
        Status result = Status::Ok;
        if (wanted) {
            for (const auto& cmd : residents)
                if (cmd.tool == tool.id) result = bus.Dispatch(cmd);
        } else if (residentsStarted) {
            if (tool.id==ToolId::Clipboard || tool.id==ToolId::TextExpander)
                result=bus.Dispatch(Summon{tool.id,"stop"});
            else result = bus.Dispatch(Dismiss{tool.id});
        }
        if (result != Status::Ok) {
            next.enabled[std::string(tool.key)] = !wanted;
            status = Status::Failed;
        }
    }
    *this = std::move(next);
    return status;
}

bool publish_shortcuts(const fs::path& data, std::string_view json) {
    if (json.size() > 131072) return false;
    static std::atomic<uint64_t> serial{0};
    const auto final = data/L"hotkeys.effective.json";
    const auto seq = serial.fetch_add(1, std::memory_order_relaxed);
    const auto temp = data/(L"hotkeys." + std::to_wstring(GetCurrentProcessId()) + L"." +
                           std::to_wstring(GetTickCount64()) + L"." + std::to_wstring(seq) + L".tmp");
    UniqueHandle file(CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                  FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!file) return false;
    DWORD written{};
    const bool complete = WriteFile(file.get(), json.data(), static_cast<DWORD>(json.size()),
                                    &written, nullptr) && written == json.size();
    file.reset();
    if (complete && MoveFileExW(temp.c_str(), final.c_str(), MOVEFILE_REPLACE_EXISTING)) return true;
    DeleteFileW(temp.c_str());
    return false;
}
}
