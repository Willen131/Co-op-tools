// Purpose: 16-language HUD mini-glossary JSON loader and compiled zh/en fallback lookup.
// Entry: ResolveHudText, FormatHudText, SetHudI18nDirectory, NormalizeHudLanguageCode.
// Layer: L2 libs/ui_d2d
// Thread: Thread-safe via mutex-protected cache and immutable fallback tables.
// Ownership: Process-lifetime cached maps; zero raw handles retained.
// License: GPL-3.0

#include "coop/ui_d2d/Acrylic.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <unordered_map>

namespace coop::ui_d2d {
namespace {

constexpr std::array<std::string_view, 16> kSupportedLanguages = {
    "zh", "zh-TW", "en", "ja", "ko", "ru", "pt-BR", "es",
    "de", "fr", "pl", "tr", "vi", "it", "id", "ar",
};

struct FallbackEntry {
    std::string_view key;
    std::wstring_view zh;
    std::wstring_view en;
};

constexpr std::array<FallbackEntry, 135> kFallbackTable = {{
    {"common.confirm", L"确认", L"Confirm"},
    {"common.cancel", L"取消", L"Cancel"},
    {"common.close", L"关闭", L"Close"},
    {"common.copy", L"复制", L"Copy"},
    {"common.save", L"保存", L"Save"},
    {"common.copied", L"已复制", L"Copied"},
    {"common.saved", L"已保存", L"Saved"},
    {"common.failed", L"操作未完成", L"Action could not be completed"},
    {"common.busy", L"当前操作正在进行中", L"Another action is in progress"},
    {"common.offline_blocked", L"纯离线模式已阻止外发请求", L"Offline mode blocked external request"},

    {"toast.snip.copied", L"截图已复制到剪贴板", L"Screenshot copied to clipboard"},
    {"toast.snip.saved", L"截图已保存", L"Screenshot saved"},
    {"toast.snip.cancelled", L"已取消截图", L"Screenshot cancelled"},

    {"toast.scroll.invalid_region", L"所选滚动区域过小或无效", L"Selected scroll region is invalid"},
    {"toast.scroll.manual_fallback", L"已切换为手动滚动拼接", L"Switched to manual scroll capture"},
    {"toast.scroll.saved", L"长截图已保存", L"Scrolling capture saved"},
    {"toast.scroll.copied", L"长截图已复制", L"Scrolling capture copied"},

    {"pin.groups", L"贴图分组", L"Pin groups"},
    {"toast.pin.empty_clipboard", L"剪贴板中没有可贴图的图像或文本", L"Clipboard has no image or text to pin"},
    {"toast.pin.created", L"已创建悬浮贴图", L"Pinned to screen"},
    {"toast.pin.ghost_on", L"已开启鼠标穿透：悬停按 F3（或按住 Ctrl+Shift 悬停）恢复", L"Click-through on: hover and press F3 (or hold Ctrl+Shift) to restore"},
    {"toast.pin.ghost_off", L"已恢复贴图交互", L"Pin interaction restored"},

    {"toast.studio.recording_started", L"录屏已开始", L"Recording started"},
    {"toast.studio.recording_saved", L"录屏已保存", L"Recording saved"},
    {"toast.studio.recording_paused", L"录屏已暂停", L"Recording paused"},
    {"toast.studio.recording_resumed", L"录屏已继续", L"Recording resumed"},
    {"toast.studio.export_failed", L"导出失败，请检查保存路径", L"Export failed; check the output path"},

    {"toast.ocr.copied", L"识别文本已复制", L"Recognized text copied"},
    {"toast.ocr.no_text", L"未检测到可识别文本", L"No text detected"},
    {"toast.ocr.offline_only", L"纯离线模式下仅使用本地识别", L"Offline mode uses local OCR only"},

    {"toast.viewer.copied", L"图片已复制", L"Image copied"},
    {"toast.viewer.deleted", L"文件已移至回收站", L"Moved to Recycle Bin"},

    {"toast.spotlight.on", L"聚光灯已开启", L"Spotlight on"},
    {"toast.spotlight.off", L"聚光灯已关闭", L"Spotlight off"},
    {"toast.keycast.on", L"按键回显已开启", L"Keycast on"},
    {"toast.keycast.off", L"按键回显已关闭", L"Keycast off"},

    {"toast.color.copied", L"已复制颜色 {0}", L"Copied color {0}"},

    {"toast.awake.on", L"防休眠已开启", L"Keep-awake enabled"},
    {"toast.awake.off", L"防休眠已关闭", L"Keep-awake disabled"},
    {"toast.dimmer.on", L"护眼调光已开启", L"Night dimmer enabled"},
    {"toast.dimmer.off", L"护眼调光已关闭", L"Night dimmer disabled"},

    {"toast.audio.switched", L"已切换音频设备：{0}", L"Switched audio output: {0}"},
    {"toast.audio.muted", L"麦克风已静音", L"Microphone muted"},
    {"toast.audio.unmuted", L"麦克风已取消静音", L"Microphone unmuted"},

    {"toast.clean_paste.done", L"已粘贴纯文本", L"Pasted as plain text"},
    {"toast.clean_paste.empty", L"剪贴板中没有文本内容", L"No text in clipboard"},

    {"toast.process.closed", L"已请求关闭进程", L"Close request sent to process"},
    {"toast.process.denied", L"权限不足或进程状态已变化", L"Insufficient permission or process changed"},

    {"toast.dialog.no_target", L"未检测到打开或保存文件对话框", L"No file dialog detected"},
    {"toast.dialog.jumped", L"已跳转至目录", L"Jumped to folder"},

    {"toast.lock.cancelled", L"已取消解锁操作", L"Unlock cancelled"},
    {"toast.lock.closed", L"已发送关闭请求", L"Close request sent"},

    {"confirm.lock.title", L"确认请求关闭占用程序", L"Confirm closing locking application"},
    {"confirm.lock.body", L"将请求关闭该程序的所有可见主窗口，未保存的工作可能丢失。不会强制结束进程。",
     L"This requests the application to close its visible windows. Unsaved work may be lost. It will not be force-killed."},
    {"confirm.lock.action", L"请求关闭", L"Request close"},

    {"confirm.process.title", L"确认结束目标进程", L"Confirm ending process"},
    {"confirm.process.body", L"请核对下方进程与端口信息，结束进程可能导致未保存数据丢失。",
     L"Verify the process and port details below. Ending this process may lose unsaved data."},
    {"confirm.process.action", L"确认结束", L"End process"},

    {"confirm.outbound.title", L"确认联网外发", L"Confirm external network request"},
    {"confirm.outbound.body", L"此操作将向外部服务发送所选内容，请确认是否继续。",
     L"This action sends selected content to an external service. Continue?"},
    {"confirm.outbound.action", L"允许发送", L"Allow send"},

    {"toast.gesture.unmatched", L"未匹配到鼠标手势", L"Gesture not recognized"},
    {"toast.snap.applied", L"窗口已吸附到分区", L"Window snapped to zone"},
    {"toast.snap.unavailable", L"当前窗口不支持分区吸附", L"Current window cannot be snapped"},
    {"toast.workspace.saved", L"工作区布局已保存", L"Workspace layout saved"},
    {"toast.workspace.restored", L"工作区布局已恢复", L"Workspace layout restored"},
    {"toast.workspace.empty", L"尚无已保存的工作区", L"No saved workspace yet"},
    {"toast.alttab.unavailable", L"没有可切换的窗口", L"No switchable windows"},
    {"toast.hotkey.unavailable", L"部分热键被系统或其他应用占用", L"Some hotkeys are in use by another app"},
    {"toast.clipboard.pasted", L"已粘贴历史条目", L"Pasted from history"},
    {"toast.clipboard.empty", L"剪贴板历史为空", L"Clipboard history is empty"},
    {"toast.todo.saved", L"待办已更新", L"To-do updated"},
    {"toast.todo.synced", L"待办同步完成", L"To-do sync complete"},

    {"scroll.extension", L"请选择 .png 或 .bmp 扩展名。", L"Choose a .png or .bmp file extension."},
    {"scroll.saving", L"正在保存长截图…", L"Saving scrolling screenshot…"},
    {"scroll.start_failed", L"无法开始长截图，请检查保存目录和选区。", L"Couldn’t start the capture. Check the save folder and the selected area."},
    {"scroll.select_region", L"拖动框选长截图区域；右键或按 Esc 取消。", L"Drag to select the scrolling area. Right-click or press Esc to cancel."},
    {"scroll.auto", L"自动", L"Auto"},
    {"scroll.manual", L"手动", L"Manual"},
    {"scroll.fallback", L"已转手动", L"Switched to manual"},
    {"scroll.height", L"{0} 像素", L"{0} px"},
    {"scroll.limit", L"已达上限，请保存。", L"Limit reached. Save the image."},
    {"scroll.overlap", L"请滚回到画面重叠处。", L"Scroll back until the images overlap."},
    {"scroll.stitched", L"已拼接", L"Stitched"},
    {"scroll.hover", L"将指针移入选区以滚动。", L"Point at the selected area to scroll."},
    {"scroll.finish_manual", L"手动滚动或结束。", L"Scroll manually or finish."},
    {"scroll.scroll_save", L"滚动或保存。", L"Scroll or save."},
    {"scroll.capture_failed", L"采集或保存失败，请检查磁盘剩余空间。", L"Capture or save failed. Check free disk space."},
    {"scroll.copy_saved", L"复制失败，已保存到 {0}", L"Couldn’t copy. Saved to {0}"},
    {"scroll.pin_saved", L"贴图失败，已保存到 {0}", L"Couldn’t pin. Saved to {0}"},
    {"scroll.title", L"长截图", L"Scrolling screenshot"},
    {"viewer.open_hint", L"按 Ctrl+O 打开图片，或将图片拖到这里。", L"Press Ctrl+O to open an image or drop one here."},
    {"viewer.preview", L"预览", L"Preview"},
    {"viewer.open_failed", L"无法打开此图片", L"Couldn’t open this image"},
    {"viewer.unknown_error", L"未知解码错误", L"Unknown decoding error"},
    {"viewer.slideshow", L"正在播放幻灯片，按空格或 F5 退出。", L"Slideshow playing. Press Space or F5 to exit."},
    {"viewer.speed", L"播放速度：{0}", L"Speed: {0}"},
    {"viewer.path_copied", L"已复制文件路径。", L"File path copied."},
    {"viewer.reveal_failed", L"无法在文件资源管理器中定位此图片。", L"Couldn’t locate the image in File Explorer."},
    {"viewer.assoc_notice", L"便携模式不会更改文件关联或注册表。", L"Portable mode leaves file associations and the registry unchanged."},
    {"viewer.open", L"打开图片", L"Open image"},
    {"viewer.copy_path", L"复制文件路径", L"Copy file path"},
    {"viewer.panorama", L"切换 360° 全景", L"Toggle 360° panorama"},
    {"viewer.toggle_theme", L"切换浅色或深色主题", L"Switch light/dark theme"},
    {"viewer.toggle_accent", L"切换陶土色或蓝色", L"Switch Clay/Blue accent"},
    {"viewer.reveal", L"在文件资源管理器中显示", L"Show in File Explorer"},
    {"viewer.assoc_help", L"文件关联说明…", L"About file associations…"},
    {"viewer.recycle", L"移至回收站", L"Move to Recycle Bin"},
    {"viewer.recycle_body", L"要将当前图片移至回收站吗？", L"Move the current image to the Recycle Bin?"},
    {"viewer.file", L"文件", L"File"},
    {"viewer.copy_failed", L"复制图片失败。", L"Couldn’t copy the image."},
    {"viewer.png_saved", L"已保存 PNG。", L"PNG saved."},
    {"viewer.png_failed", L"保存 PNG 失败。", L"Couldn’t save the PNG."},
    {"viewer.filter_supported", L"所有支持的图像", L"All supported images"},
    {"viewer.filter_all_files", L"所有文件 (*.*)", L"All files (*.*)"},
    {"viewer.actual_size", L"原始尺寸", L"Actual size"},
    {"viewer.fullscreen", L"切换全屏", L"Fullscreen"},
    {"viewer.exit_fullscreen", L"退出全屏", L"Exit fullscreen"},
    {"viewer.previous_image", L"上一张", L"Previous image"},
    {"viewer.next_image", L"下一张", L"Next image"},
    {"viewer.play_slideshow", L"播放幻灯片", L"Play slideshow"},
    {"viewer.stop_slideshow", L"停止幻灯片", L"Stop slideshow"},
    {"viewer.zoom_out", L"缩小", L"Zoom out"},
    {"viewer.zoom_in", L"放大", L"Zoom in"},
    {"viewer.rotate_ccw", L"逆时针旋转", L"Rotate counterclockwise"},
    {"viewer.rotate_cw", L"顺时针旋转", L"Rotate clockwise"},
    {"viewer.flip_horizontal", L"水平翻转", L"Flip horizontal"},
    {"viewer.flip_vertical", L"垂直翻转", L"Flip vertical"},
    {"viewer.animation_play", L"播放动图", L"Play animation"},
    {"viewer.animation_pause", L"暂停动图", L"Pause animation"},
    {"viewer.previous_frame", L"上一帧", L"Previous frame"},
    {"viewer.next_frame", L"下一帧", L"Next frame"},
    {"viewer.cycle_speed", L"切换播放倍速", L"Cycle playback speed"},
    {"viewer.loading", L"正在加载…", L"Loading…"},
    {"viewer.title", L"Co-op Tools 看图器", L"Co-op Tools Photo Viewer"},
}};

constexpr auto MakeCanonicalKeys() noexcept {
    std::array<std::string_view, kFallbackTable.size()> keys{};
    for (size_t i = 0; i < kFallbackTable.size(); ++i) {
        keys[i] = kFallbackTable[i].key;
    }
    return keys;
}

constexpr auto kCanonicalKeys = MakeCanonicalKeys();

std::wstring Utf8ToWide(std::string_view utf8) {
    if (utf8.empty()) return {};
    const int needed = MultiByteToWideChar(
        CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (needed <= 0) return {};
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(
        CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), needed);
    return out;
}

void AppendUtf8CodePoint(std::string& out, uint32_t cp) {
    if (cp <= 0x7Fu) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FFu) {
        out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0xFFFFu) {
        out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0x10FFFFu) {
        out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
}

bool ParseHex4(std::string_view src, size_t pos, uint16_t* out) noexcept {
    if (pos + 4 > src.size()) return false;
    uint16_t val = 0;
    for (size_t i = 0; i < 4; ++i) {
        const char c = src[pos + i];
        uint16_t d = 0;
        if (c >= '0' && c <= '9') d = static_cast<uint16_t>(c - '0');
        else if (c >= 'a' && c <= 'f') d = static_cast<uint16_t>(10 + c - 'a');
        else if (c >= 'A' && c <= 'F') d = static_cast<uint16_t>(10 + c - 'A');
        else return false;
        val = static_cast<uint16_t>((val << 4) | d);
    }
    *out = val;
    return true;
}

bool ParseJsonString(std::string_view src, size_t& pos, std::string& out) {
    while (pos < src.size() && std::isspace(static_cast<unsigned char>(src[pos]))) ++pos;
    if (pos >= src.size() || src[pos] != '"') return false;
    ++pos;
    out.clear();
    while (pos < src.size()) {
        const char c = src[pos++];
        if (c == '"') return true;
        if (c != '\\') {
            out.push_back(c);
            continue;
        }
        if (pos >= src.size()) return false;
        const char esc = src[pos++];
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
                uint16_t u1 = 0;
                if (!ParseHex4(src, pos, &u1)) return false;
                pos += 4;
                uint32_t cp = u1;
                if (u1 >= 0xD800u && u1 <= 0xDBFFu) {
                    if (pos + 6 <= src.size() && src[pos] == '\\' && src[pos + 1] == 'u') {
                        uint16_t u2 = 0;
                        if (ParseHex4(src, pos + 2, &u2) && u2 >= 0xDC00u && u2 <= 0xDFFFu) {
                            pos += 6;
                            cp = 0x10000u + ((static_cast<uint32_t>(u1 - 0xD800u) << 10) |
                                             static_cast<uint32_t>(u2 - 0xDC00u));
                        } else {
                            cp = 0xFFFDu;
                        }
                    } else {
                        cp = 0xFFFDu;
                    }
                } else if (u1 >= 0xDC00u && u1 <= 0xDFFFu) {
                    cp = 0xFFFDu;
                }
                AppendUtf8CodePoint(out, cp);
                break;
            }
            default:
                return false;
        }
    }
    return false;
}

std::unordered_map<std::string, std::wstring> ParseFlatHudJson(std::string_view jsonText) {
    std::unordered_map<std::string, std::wstring> out;
    size_t pos = 0;
    if (jsonText.size() >= 3 &&
        static_cast<unsigned char>(jsonText[0]) == 0xEF &&
        static_cast<unsigned char>(jsonText[1]) == 0xBB &&
        static_cast<unsigned char>(jsonText[2]) == 0xBF) {
        pos = 3;
    }
    auto skipWs = [&]() {
        while (pos < jsonText.size() && std::isspace(static_cast<unsigned char>(jsonText[pos]))) ++pos;
    };
    skipWs();
    if (pos >= jsonText.size() || jsonText[pos] != '{') return out;
    ++pos;
    while (pos < jsonText.size()) {
        skipWs();
        if (pos >= jsonText.size() || jsonText[pos] == '}') break;
        std::string key, val;
        if (!ParseJsonString(jsonText, pos, key)) break;
        skipWs();
        if (pos >= jsonText.size() || jsonText[pos] != ':') break;
        ++pos;
        if (!ParseJsonString(jsonText, pos, val)) break;
        if (!key.empty() && !val.empty()) {
            out[std::move(key)] = Utf8ToWide(val);
        }
        skipWs();
        if (pos < jsonText.size() && jsonText[pos] == ',') {
            ++pos;
        }
    }
    return out;
}

std::wstring DiscoverDefaultHudI18nDir() {
    namespace fs = std::filesystem;
    std::wstring exeBuf(32768, L'\0');
    const DWORD len = GetModuleFileNameW(nullptr, exeBuf.data(), static_cast<DWORD>(exeBuf.size()));
    if (len > 0 && len < exeBuf.size()) {
        exeBuf.resize(len);
        fs::path cur = fs::path(exeBuf).parent_path();
        for (int depth = 0; depth < 5 && !cur.empty(); ++depth) {
            const fs::path candidate = cur / L"resources" / L"i18n" / L"hud";
            std::error_code ec;
            if (fs::is_directory(candidate, ec)) {
                return candidate.wstring();
            }
            const fs::path parent = cur.parent_path();
            if (parent == cur) break;
            cur = parent;
        }
    }
    return L"resources\\i18n\\hud";
}

struct HudI18nStore {
    std::mutex mutex;
    std::wstring dir;
    bool dirExplicit = false;
    std::unordered_map<std::string, std::unordered_map<std::string, std::wstring>> cache;

    const std::unordered_map<std::string, std::wstring>& LoadLocked(const std::string& lang) {
        auto it = cache.find(lang);
        if (it != cache.end()) return it->second;

        if (!dirExplicit && dir.empty()) {
            dir = DiscoverDefaultHudI18nDir();
        }
        std::unordered_map<std::string, std::wstring> parsed;
        if (!dir.empty()) {
            namespace fs = std::filesystem;
            const fs::path filePath = fs::path(dir) / (Utf8ToWide(lang) + L".json");
            std::ifstream ifs(filePath, std::ios::binary);
            if (ifs) {
                std::ostringstream ss;
                ss << ifs.rdbuf();
                parsed = ParseFlatHudJson(ss.str());
            }
        }
        auto [inserted, _] = cache.emplace(lang, std::move(parsed));
        return inserted->second;
    }
};

HudI18nStore& Store() noexcept {
    static HudI18nStore s;
    return s;
}

std::wstring LookupCompiledFallback(std::string_view key, bool preferZh) {
    for (const auto& entry : kFallbackTable) {
        if (entry.key == key) {
            return std::wstring(preferZh ? entry.zh : entry.en);
        }
    }
    return {};
}

} // namespace

std::string NormalizeHudLanguageCode(std::string_view rawCode) {
    std::string low;
    low.reserve(rawCode.size());
    for (char c : rawCode) {
        if (c == '_') low.push_back('-');
        else if (!std::isspace(static_cast<unsigned char>(c))) {
            low.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
        }
    }
    if (low.empty()) return "en";
    if (low == "zh-tw" || low == "zh-hk" || low == "zh-mo" || low == "zh-hant") return "zh-TW";
    if (low == "zh" || low == "zh-cn" || low == "zh-sg" || low == "zh-hans") return "zh";
    if (low == "pt" || low == "pt-br") return "pt-BR";
    if (low.starts_with("en")) return "en";
    if (low.starts_with("ja")) return "ja";
    if (low.starts_with("ko")) return "ko";
    if (low.starts_with("ru")) return "ru";
    if (low.starts_with("es")) return "es";
    if (low.starts_with("de")) return "de";
    if (low.starts_with("fr")) return "fr";
    if (low.starts_with("pl")) return "pl";
    if (low.starts_with("tr")) return "tr";
    if (low.starts_with("vi")) return "vi";
    if (low.starts_with("it")) return "it";
    if (low.starts_with("id")) return "id";
    if (low.starts_with("ar")) return "ar";
    return "en";
}

bool IsRtlHudLanguage(std::string_view langCode) noexcept {
    try {
        return NormalizeHudLanguageCode(langCode) == "ar";
    } catch (...) {
        return false;
    }
}

std::span<const std::string_view> SupportedHudLanguageCodes() noexcept {
    return kSupportedLanguages;
}

std::span<const std::string_view> CanonicalHudI18nKeys() noexcept {
    return kCanonicalKeys;
}

void SetHudI18nDirectory(const std::wstring& dirPath) {
    auto& store = Store();
    std::lock_guard lock(store.mutex);
    store.dir = dirPath;
    store.dirExplicit = !dirPath.empty();
    store.cache.clear();
}

std::wstring GetHudI18nDirectory() {
    auto& store = Store();
    std::lock_guard lock(store.mutex);
    if (!store.dirExplicit && store.dir.empty()) {
        store.dir = DiscoverDefaultHudI18nDir();
    }
    return store.dir;
}

void ReloadHudI18nCache() noexcept {
    auto& store = Store();
    std::lock_guard lock(store.mutex);
    store.cache.clear();
}

std::wstring ResolveHudText(std::string_view key, std::string_view languageOverride) {
    const std::string lang = languageOverride.empty()
        ? NormalizeHudLanguageCode(CurrentAppearance().language)
        : NormalizeHudLanguageCode(languageOverride);
    const std::string keyStr(key);
    {
        auto& store = Store();
        std::lock_guard lock(store.mutex);
        const auto& langMap = store.LoadLocked(lang);
        if (auto it = langMap.find(keyStr); it != langMap.end() && !it->second.empty()) {
            return it->second;
        }
        if (lang != "en") {
            const auto& enMap = store.LoadLocked("en");
            if (auto it = enMap.find(keyStr); it != enMap.end() && !it->second.empty()) {
                return it->second;
            }
        }
    }
    const bool preferZh = (lang == "zh" || lang == "zh-TW");
    std::wstring compiled = LookupCompiledFallback(key, preferZh);
    if (!compiled.empty()) return compiled;
    // Never return empty string; gracefully humanize unknown key tail.
    const size_t dot = key.rfind('.');
    return Utf8ToWide(dot == std::string_view::npos ? key : key.substr(dot + 1));
}

std::wstring FormatHudText(
    std::string_view key,
    std::span<const std::wstring_view> args,
    std::string_view languageOverride) {
    const std::wstring tmpl = ResolveHudText(key, languageOverride);
    if (args.empty()) return tmpl;
    std::wstring result;
    result.reserve(tmpl.size() + 16);
    for (size_t pos = 0; pos < tmpl.size();) {
        if (tmpl[pos] == L'{') {
            size_t end = pos + 1;
            size_t idx = 0;
            bool valid = (end < tmpl.size() && tmpl[end] >= L'0' && tmpl[end] <= L'9');
            while (valid && end < tmpl.size() && tmpl[end] >= L'0' && tmpl[end] <= L'9') {
                idx = idx * 10 + static_cast<size_t>(tmpl[end] - L'0');
                if (idx >= args.size()) { valid = false; break; }
                ++end;
            }
            if (valid && end < tmpl.size() && tmpl[end] == L'}') {
                result.append(args[idx]);
                pos = end + 1;
                continue;
            }
        }
        result.push_back(tmpl[pos++]);
    }
    return result;
}

} // namespace coop::ui_d2d
