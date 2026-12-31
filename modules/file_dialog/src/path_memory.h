// Purpose: Per-app dialog path memory, pinned workspace, MRU, favorites, blacklist and sandbox I/O
// Entry: PathMemoryManager
// Layer: L4 file_dialog (private)
// Thread: Thread-safe (internal mutex)
// Ownership: Owned state; persists strictly to configured portable/sandbox directory
// License: GPL-3.0
#pragma once
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace coop::file_dialog::detail {

struct AppMemoryItem {
    std::string processName;
    std::string lastPath;
    std::string fixedWorkspace;
    bool isFixed{false};
    uint64_t lastUsedTimestamp{0};
};

struct DialogConfig {
    bool enabled{true};
    bool perAppMemory{true};
    bool quickSwitch{true};
    bool autoSwitch{true};
    bool ribbonEnabled{true};
    bool inlineSearchEnabled{true};
    bool directTypeInDialog{true};
    bool directTypeInExplorer{false};
    bool includeSystemRecent{true};
    std::string ribbonPosition{"top-right"};
    std::string quickJumpHotkey{"Ctrl+G"};
    std::string inlineSearchHotkey{"Ctrl+Shift+G"};
};

class PathMemoryManager {
public:
    PathMemoryManager() = default;

    void setStorageDirectory(const std::filesystem::path& dir);
    bool load();
    bool save() const;

    DialogConfig getConfig() const;
    void setConfig(const DialogConfig& cfg);

    void recordAppPath(std::string_view processName, std::string_view folderPath);
    void recordAppSelection(std::string_view processName,
                            std::string_view selectedPath,
                            std::string_view currentFolder = {});
    std::string getAppPath(std::string_view processName) const;
    std::string getEffectiveAppPath(std::string_view processName) const;
    std::string fixedWorkspace(std::string_view processName) const;
    void setAppFixedWorkspace(std::string_view processName, std::string_view workspacePath, bool isFixed);
    void removeAppMemory(std::string_view processName);
    void clearAppMemories();
    std::vector<AppMemoryItem> getAllAppMemories() const;

    void recordRecentPath(std::string_view folderPath);
    std::vector<std::string> getRecentPaths(size_t maxCount = 10) const;
    void clearRecentPaths();

    std::vector<std::string> getFavorites() const;
    void setFavorites(const std::vector<std::string>& favorites);
    void addFavorite(std::string_view folderPath);
    void removeFavorite(std::string_view folderPath);

    bool isProcessBlacklisted(std::string_view processName) const;
    std::vector<std::string> getBlacklist() const;
    void setBlacklist(const std::vector<std::string>& list);

    static std::string directoryForSelection(std::string_view selectedPath,
                                             std::string_view currentFolder = {});
    static std::string sanitizeHotkeyString(std::string_view raw, std::string_view fallback);
    static std::string sanitizeRibbonPosition(std::string_view pos);

private:
    static std::string canonicalProcessKey(std::string_view processName);
    static std::string normalizeUtf8Dir(std::string_view path);

    mutable std::mutex mutex_;
    std::filesystem::path storageDir_;
    DialogConfig config_{};
    std::unordered_map<std::string, AppMemoryItem> appMemories_;
    std::vector<std::string> recentPaths_;
    std::vector<std::string> favorites_;
    std::vector<std::string> blacklist_;
};

} // namespace coop::file_dialog::detail
