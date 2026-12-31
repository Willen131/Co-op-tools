// Purpose: PathMemoryManager implementation with isolated portable/sandbox persistence
// Entry: PathMemoryManager
// Layer: L4 file_dialog (private)
// Thread: Thread-safe (internal mutex)
// Ownership: Writes only inside explicitly configured storage directory (no registry)
// License: GPL-3.0
#include "path_memory.h"
#include <coop/foundation.h>
#include <atomic>
#include "dialog_policy.h"
#include <algorithm>
#include <charconv>
#include <chrono>
#include <fstream>
#include <sstream>

namespace coop::file_dialog::detail {
namespace {
uint64_t nowUnixSeconds() noexcept {
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::seconds>(now).count());
}

std::string trimAscii(std::string_view sv) {
    size_t a = 0, b = sv.size();
    while (a < b && static_cast<unsigned char>(sv[a]) <= ' ') ++a;
    while (b > a && static_cast<unsigned char>(sv[b - 1]) <= ' ') --b;
    return std::string(sv.substr(a, b - a));
}

std::string toLowerAscii(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (char c : sv) {
        out.push_back((c >= 'A' && c <= 'Z') ? static_cast<char>(c + ('a' - 'A')) : c);
    }
    return out;
}

std::string sanitizeField(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (char c : sv) {
        if (c == '\t' || c == '\r' || c == '\n') continue;
        out.push_back(c);
    }
    return out;
}

std::vector<std::string> splitTab(std::string_view line) {
    std::vector<std::string> parts;
    size_t pos = 0;
    while (pos <= line.size()) {
        const size_t tab = line.find('\t', pos);
        if (tab == std::string_view::npos) {
            parts.emplace_back(line.substr(pos));
            break;
        }
        parts.emplace_back(line.substr(pos, tab - pos));
        pos = tab + 1;
    }
    return parts;
}
} // namespace

void PathMemoryManager::setStorageDirectory(const std::filesystem::path& dir) {
    std::lock_guard lock(mutex_);
    storageDir_ = dir;
}

std::string PathMemoryManager::canonicalProcessKey(std::string_view processName) {
    std::string s = trimAscii(processName);
    const size_t sep = s.find_last_of("\\/");
    if (sep != std::string::npos) s = s.substr(sep + 1);
    return toLowerAscii(s);
}

std::string PathMemoryManager::normalizeUtf8Dir(std::string_view path) {
    if (path.find('\0') != std::string_view::npos) return {};
    std::string s = trimAscii(sanitizeField(path));
    for (char& c : s) if (c == '/') c = '\\';
    if (s.size() >= 8 && _strnicmp(s.c_str(), "\\\\?\\UNC\\", 8) == 0) s.replace(0, 8, "\\\\");
    else if (s.size() >= 4 && _strnicmp(s.c_str(), "\\\\?\\", 4) == 0) s.erase(0, 4);
    while (s.size() > 3 && s.back() == '\\') s.pop_back();
    return s;
}

std::string PathMemoryManager::sanitizeRibbonPosition(std::string_view pos) {
    const std::string low = toLowerAscii(trimAscii(pos));
    if (low == "top-right" || low == "top-center" || low == "bottom-right" ||
        low == "bottom-center" || low == "top" || low == "bottom") {
        return low;
    }
    return "top-right";
}

std::string PathMemoryManager::sanitizeHotkeyString(std::string_view raw, std::string_view fallback) {
    const std::string t = trimAscii(raw);
    if (t.empty()) return {};
    const std::string low = toLowerAscii(t);
    if (low == "none" || low == "disabled" || low == "off") return {};
    const bool hasMod = low.find("ctrl") != std::string::npos ||
                        low.find("alt") != std::string::npos ||
                        low.find("win") != std::string::npos;
    if (!hasMod) return std::string(fallback);
    if (low == "win+l") return std::string(fallback);
    return t;
}

DialogConfig PathMemoryManager::getConfig() const {
    std::lock_guard lock(mutex_);
    return config_;
}

void PathMemoryManager::setConfig(const DialogConfig& cfg) {
    std::lock_guard lock(mutex_);
    config_ = cfg;
    config_.ribbonPosition = sanitizeRibbonPosition(cfg.ribbonPosition);
    config_.quickJumpHotkey = sanitizeHotkeyString(cfg.quickJumpHotkey, "Ctrl+G");
    config_.inlineSearchHotkey = sanitizeHotkeyString(cfg.inlineSearchHotkey, "Ctrl+Shift+G");
}

std::string PathMemoryManager::directoryForSelection(std::string_view selectedPath,
                                                     std::string_view currentFolder) {
    std::string sel = trimAscii(selectedPath);
    if (sel.empty()) return normalizeUtf8Dir(currentFolder);
    for (char& c : sel) if (c == '/') c = '\\';
    const std::string cur = normalizeUtf8Dir(currentFolder);
    const bool hasRoot = (sel.size() >= 3 && std::isalpha(static_cast<unsigned char>(sel[0])) && sel[1] == ':' && sel[2] == '\\') ||
                         (sel.size() >= 2 && sel[0] == '\\' && sel[1] == '\\');
    std::filesystem::path p = hasRoot ? std::filesystem::path(utf8ToWide(sel))
                                      : (cur.empty() ? std::filesystem::path(utf8ToWide(sel))
                                                     : std::filesystem::path(utf8ToWide(cur)) / utf8ToWide(sel));
    p = p.lexically_normal();
    std::error_code ec;
    auto probePath = p;
    if (auto lp = foundation::long_path(p.native())) probePath = std::filesystem::path(lp.value());
    const bool isDir = std::filesystem::is_directory(probePath, ec) && !ec;
    if (isDir) {
        std::string normCur = cur;
        std::string normSel = normalizeUtf8Dir(wideToUtf8(p.native()));
        if (!normCur.empty() && _stricmp(normCur.c_str(), normSel.c_str()) == 0) {
            return normCur;
        }
        std::string parent = normalizeUtf8Dir(wideToUtf8(p.parent_path().native()));
        if (!normCur.empty() && !parent.empty() && _stricmp(parent.c_str(), normCur.c_str()) == 0) {
            return normCur;
        }
        return normSel;
    }
    if (p.has_parent_path()) return normalizeUtf8Dir(wideToUtf8(p.parent_path().native()));
    return cur;
}

void PathMemoryManager::recordAppPath(std::string_view processName, std::string_view folderPath) {
    const std::string key = canonicalProcessKey(processName);
    const std::string dir = normalizeUtf8Dir(folderPath);
    if (key.empty() || dir.empty()) return;
    std::lock_guard lock(mutex_);
    if (!config_.enabled || !config_.perAppMemory) return;
    auto& item = appMemories_[key];
    item.processName = key;
    item.lastPath = dir;
    item.lastUsedTimestamp = nowUnixSeconds();
}

void PathMemoryManager::recordAppSelection(std::string_view processName,
                                           std::string_view selectedPath,
                                           std::string_view currentFolder) {
    const std::string dir = directoryForSelection(selectedPath, currentFolder);
    if (!dir.empty()) {
        recordAppPath(processName, dir);
        recordRecentPath(dir);
    }
}

std::string PathMemoryManager::getAppPath(std::string_view processName) const {
    const std::string key = canonicalProcessKey(processName);
    std::lock_guard lock(mutex_);
    if (auto it = appMemories_.find(key); it != appMemories_.end()) return it->second.lastPath;
    return {};
}

std::string PathMemoryManager::getEffectiveAppPath(std::string_view processName) const {
    const std::string key = canonicalProcessKey(processName);
    std::lock_guard lock(mutex_);
    auto it = appMemories_.find(key);
    if (it == appMemories_.end()) return {};
    if (it->second.isFixed && !it->second.fixedWorkspace.empty()) return it->second.fixedWorkspace;
    return it->second.lastPath;
}

std::string PathMemoryManager::fixedWorkspace(std::string_view processName) const {
    const auto key = canonicalProcessKey(processName);
    std::lock_guard lock(mutex_);
    if (!key.empty() && config_.enabled && config_.perAppMemory && config_.quickSwitch) {
        auto it = appMemories_.find(key);
        if (it != appMemories_.end() && it->second.isFixed) return it->second.fixedWorkspace;
    }
    return {};
}

void PathMemoryManager::setAppFixedWorkspace(std::string_view processName,
                                             std::string_view workspacePath,
                                             bool isFixed) {
    const std::string key = canonicalProcessKey(processName);
    if (key.empty()) return;
    std::lock_guard lock(mutex_);
    auto& item = appMemories_[key];
    item.processName = key;
    item.fixedWorkspace = normalizeUtf8Dir(workspacePath);
    item.isFixed = isFixed && !item.fixedWorkspace.empty();
    item.lastUsedTimestamp = nowUnixSeconds();
}

void PathMemoryManager::removeAppMemory(std::string_view processName) {
    std::lock_guard lock(mutex_);
    appMemories_.erase(canonicalProcessKey(processName));
}

void PathMemoryManager::clearAppMemories() {
    std::lock_guard lock(mutex_);
    appMemories_.clear();
}

std::vector<AppMemoryItem> PathMemoryManager::getAllAppMemories() const {
    std::lock_guard lock(mutex_);
    std::vector<AppMemoryItem> out;
    out.reserve(appMemories_.size());
    for (const auto& [_, v] : appMemories_) out.push_back(v);
    std::sort(out.begin(), out.end(), [](const AppMemoryItem& a, const AppMemoryItem& b) {
        return a.lastUsedTimestamp > b.lastUsedTimestamp;
    });
    return out;
}

void PathMemoryManager::recordRecentPath(std::string_view folderPath) {
    const std::string dir = normalizeUtf8Dir(folderPath);
    if (dir.empty()) return;
    std::lock_guard lock(mutex_);
    recentPaths_.erase(std::remove_if(recentPaths_.begin(), recentPaths_.end(),
        [&](const std::string& p) { return _stricmp(p.c_str(), dir.c_str()) == 0; }),
        recentPaths_.end());
    recentPaths_.insert(recentPaths_.begin(), dir);
    if (recentPaths_.size() > 64) recentPaths_.resize(64);
}

std::vector<std::string> PathMemoryManager::getRecentPaths(size_t maxCount) const {
    std::lock_guard lock(mutex_);
    if (recentPaths_.size() <= maxCount) return recentPaths_;
    return {recentPaths_.begin(), recentPaths_.begin() + static_cast<std::ptrdiff_t>(maxCount)};
}

void PathMemoryManager::clearRecentPaths() {
    std::lock_guard lock(mutex_);
    recentPaths_.clear();
}

std::vector<std::string> PathMemoryManager::getFavorites() const {
    std::lock_guard lock(mutex_);
    return favorites_;
}

void PathMemoryManager::setFavorites(const std::vector<std::string>& favorites) {
    std::lock_guard lock(mutex_);
    favorites_.clear();
    for (const auto& f : favorites) {
        const std::string n = normalizeUtf8Dir(f);
        if (!n.empty()) favorites_.push_back(n);
    }
}

void PathMemoryManager::addFavorite(std::string_view folderPath) {
    const std::string dir = normalizeUtf8Dir(folderPath);
    if (dir.empty()) return;
    std::lock_guard lock(mutex_);
    for (const auto& f : favorites_) {
        if (_stricmp(f.c_str(), dir.c_str()) == 0) return;
    }
    favorites_.push_back(dir);
}

void PathMemoryManager::removeFavorite(std::string_view folderPath) {
    const std::string dir = normalizeUtf8Dir(folderPath);
    std::lock_guard lock(mutex_);
    favorites_.erase(std::remove_if(favorites_.begin(), favorites_.end(),
        [&](const std::string& p) { return _stricmp(p.c_str(), dir.c_str()) == 0; }),
        favorites_.end());
}

bool PathMemoryManager::isProcessBlacklisted(std::string_view processName) const {
    const std::string key = canonicalProcessKey(processName);
    if (key.empty()) return false;
    std::lock_guard lock(mutex_);
    for (const auto& b : blacklist_) {
        if (canonicalProcessKey(b) == key) return true;
    }
    return false;
}

std::vector<std::string> PathMemoryManager::getBlacklist() const {
    std::lock_guard lock(mutex_);
    return blacklist_;
}

void PathMemoryManager::setBlacklist(const std::vector<std::string>& list) {
    std::lock_guard lock(mutex_);
    blacklist_.clear();
    for (const auto& b : list) {
        const std::string k = canonicalProcessKey(b);
        if (!k.empty()) blacklist_.push_back(k);
    }
}

bool PathMemoryManager::save() const {
    std::lock_guard lock(mutex_);
    if (storageDir_.empty()) return false;
    std::error_code ec;
    const auto longDir = foundation::long_path(storageDir_.native());
    std::filesystem::create_directories(longDir ? std::filesystem::path(longDir.value()) : storageDir_, ec);
    if (ec) return false;
    const auto target = storageDir_ / L"file_dialog_memory.tsv";
    auto temp = target;
    static std::atomic<unsigned long> sequence{};
    temp += L"." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(GetTickCount64())
          + L"." + std::to_wstring(++sequence) + L".tmp";
    const auto longTemp = foundation::long_path(temp.native());
    const auto longTarget = foundation::long_path(target.native());
    const std::wstring tempPath = longTemp ? longTemp.value() : temp.native();
    const std::wstring targetPath = longTarget ? longTarget.value() : target.native();
    std::ostringstream out;
    if (!out) return false;
    out << "CFG\t" << config_.enabled << '\t' << config_.perAppMemory << '\t'
        << config_.quickSwitch << '\t' << config_.autoSwitch << '\t'
        << config_.ribbonEnabled << '\t' << config_.inlineSearchEnabled << '\t'
        << config_.directTypeInDialog << '\t' << config_.directTypeInExplorer << '\t'
        << config_.includeSystemRecent << '\t' << sanitizeField(config_.ribbonPosition) << '\t'
        << sanitizeField(config_.quickJumpHotkey) << '\t'
        << sanitizeField(config_.inlineSearchHotkey) << '\n';
    for (const auto& [k, v] : appMemories_) {
        out << "APP\t" << sanitizeField(k) << '\t' << sanitizeField(v.lastPath) << '\t'
            << sanitizeField(v.fixedWorkspace) << '\t' << (v.isFixed ? 1 : 0) << '\t'
            << v.lastUsedTimestamp << '\n';
    }
    for (const auto& r : recentPaths_) out << "REC\t" << sanitizeField(r) << '\n';
    for (const auto& f : favorites_) out << "FAV\t" << sanitizeField(f) << '\n';
    for (const auto& b : blacklist_) out << "BLK\t" << sanitizeField(b) << '\n';
    if (!out.good()) return false;
    const auto contents = out.view();
    HANDLE file = CreateFileW(tempPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    auto writeAll = [file](const void* source, size_t bytes) noexcept {
        auto cursor = static_cast<const char*>(source);
        while (bytes) {
            DWORD written{};
            const auto chunk = static_cast<DWORD>((std::min)(bytes, size_t{1 << 20}));
            if (!WriteFile(file, cursor, chunk, &written, nullptr) || !written) return false;
            bytes -= written;
            cursor += written;
        }
        return true;
    };
    const bool saved = writeAll(contents.data(), contents.size()) && FlushFileBuffers(file);
    const bool closed = CloseHandle(file) != FALSE;
    if (saved && closed && MoveFileExW(tempPath.c_str(), targetPath.c_str(),
                                       MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
    DeleteFileW(tempPath.c_str());
    return false;
}

bool PathMemoryManager::load() {
    std::lock_guard lock(mutex_);
    if (storageDir_.empty()) return false;
    const auto target = storageDir_ / L"file_dialog_memory.tsv";
    const auto longTarget = foundation::long_path(target.native());
    std::ifstream in(longTarget ? std::filesystem::path(longTarget.value()) : target, std::ios::binary);
    if (!in) return false;
    appMemories_.clear();
    recentPaths_.clear();
    favorites_.clear();
    blacklist_.clear();
    auto pushUnique = [](std::vector<std::string>& dst, std::string value, size_t limit) {
        if (value.empty() || dst.size() >= limit) return;
        for (const auto& existing : dst) {
            if (_stricmp(existing.c_str(), value.c_str()) == 0) return;
        }
        dst.push_back(std::move(value));
    };
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const auto p = splitTab(line);
        if (p.empty()) continue;
        if (p[0] == "CFG" && p.size() >= 13) {
            config_.enabled = p[1] == "1";
            config_.perAppMemory = p[2] == "1";
            config_.quickSwitch = p[3] == "1";
            config_.autoSwitch = p[4] == "1";
            config_.ribbonEnabled = p[5] == "1";
            config_.inlineSearchEnabled = p[6] == "1";
            config_.directTypeInDialog = p[7] == "1";
            config_.directTypeInExplorer = p[8] == "1";
            config_.includeSystemRecent = p[9] == "1";
            config_.ribbonPosition = sanitizeRibbonPosition(p[10]);
            config_.quickJumpHotkey = sanitizeHotkeyString(p[11], "Ctrl+G");
            config_.inlineSearchHotkey = sanitizeHotkeyString(p[12], "Ctrl+Shift+G");
        } else if (p[0] == "APP" && p.size() >= 6) {
            const std::string key = canonicalProcessKey(p[1]);
            if (key.empty()) continue;
            uint64_t ts = 0;
            (void)std::from_chars(p[5].data(), p[5].data() + p[5].size(), ts);
            const std::string last = normalizeUtf8Dir(p[2]);
            const std::string fixed = normalizeUtf8Dir(p[3]);
            AppMemoryItem item{key, last, fixed, (p[4] == "1") && !fixed.empty(), ts};
            appMemories_[item.processName] = std::move(item);
        } else if (p[0] == "REC" && p.size() >= 2) {
            pushUnique(recentPaths_, normalizeUtf8Dir(p[1]), 64u);
        } else if (p[0] == "FAV" && p.size() >= 2) {
            pushUnique(favorites_, normalizeUtf8Dir(p[1]), 256u);
        } else if (p[0] == "BLK" && p.size() >= 2) {
            pushUnique(blacklist_, canonicalProcessKey(p[1]), 256u);
        }
    }
    return true;
}

} // namespace coop::file_dialog::detail
