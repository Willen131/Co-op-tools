// Purpose: Single-column 3-tier full-frame editor layout, input, and Direct2D rendering
// Entry: editorResetSession, editorRebuildControls, editorSyncWindowSize, editorPaint
// Layer: L4 capture_studio
// Thread: Host UI thread only
// Ownership: Stateless routines operating on caller-owned StudioState
// License: GPL-3.0
#pragma once

#include <d2d1.h>
#include <windows.h>

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace coop::capture_studio {
namespace fs = std::filesystem;

struct StudioState;
enum class Action;
enum class DrawerTab : uint8_t;
enum class Sid : uint16_t;

// Curated 8-theme canvas gradient pairs (matches timeline.cpp project() exactly).
inline constexpr std::array<std::array<uint32_t, 2>, 8> kEditorCanvasPairs{{
    {{0xf6e7dfu, 0xcfaa96u}},
    {{0x211e36u, 0xad6088u}},
    {{0x9bded8u, 0x245877u}},
    {{0xfad3a1u, 0xe97166u}},
    {{0xc5d8ffu, 0x544497u}},
    {{0x153b38u, 0x71ae79u}},
    {{0xf5f1dfu, 0xb6c6abu}},
    {{0x374052u, 0x101318u}},
}};

// Single source of truth for 3-tier fixed-height geometry & button index contracts.
inline constexpr float kEditorTopBarH = 44.f;
inline constexpr float kEditorTier3H = 148.f;
inline constexpr float kEditorTimelineMargin = 18.f;
inline constexpr float kEditorClipGap = 5.f;
inline constexpr int kEditorPlayButtonIndex = 0;
inline constexpr int kEditorCanvasPillIndex = 8;
inline constexpr int kEditorMp4ButtonIndex = 10;

struct FormatMenuEntry {
    Action action;
    Sid title;
    Sid desc;
    bool enabled = true;
};

void editorResetSession(StudioState& s, const fs::path& autoSaveTarget);
void editorRebuildControls(StudioState& s);
void editorSyncWindowSize(StudioState& s, bool initialPlacement);
void editorPaint(StudioState& s, ID2D1RenderTarget* target);
bool editorHandleMouse(StudioState& s, UINT msg, WPARAM wp, LPARAM lp, LRESULT& out);
bool editorHandleKey(StudioState& s, UINT msg, WPARAM wp, LPARAM lp, LRESULT& out);
bool editorHandleIme(StudioState& s, UINT msg, WPARAM wp, LPARAM lp, LRESULT& out);
bool editorHandleCursor(StudioState& s, LPARAM lp);
bool editorCopyOutputFile(StudioState& s);
bool editorOpenStagedFolder(StudioState& s);

// Shared state guards, coordinate mappers, formatting, and inline-edit helpers.
bool isTextInputActive(const StudioState& s) noexcept;
bool editorAnyFloatingOpen(const StudioState& s) noexcept;
void editorCloseFloatingOverlays(StudioState& s) noexcept;
int editorSyncSelectedClip(StudioState& s) noexcept;
bool editorPtIn(const D2D1_RECT_F& r, float x, float y) noexcept;
int editorHitButton(const StudioState& s, float x, float y) noexcept;
float editorFrameX(const StudioState& s, int frame) noexcept;
int editorXToFrame(const StudioState& s, float x) noexcept;
std::wstring editorTimeText(int frame, int hz);
std::wstring editorSecondsText(int frames, int hz);
std::wstring editorSegmentBadgeText(const StudioState& s);
std::wstring editorSegmentTagText(int oneBasedIndex, bool current);
std::wstring editorFormatSizeText(const StudioState& s, Action formatAction);
bool editorButtonDisabled(const StudioState& s, Action action) noexcept;
std::vector<FormatMenuEntry> editorFormatEntries(const StudioState& s);
std::wstring_view editorImeComposition() noexcept;
std::wstring& editorInlineCompositionRef() noexcept;
bool editorValidFilenameChar(wchar_t ch) noexcept;
std::wstring editorSanitizeSingleLine(std::wstring_view raw, bool filenameMode);
size_t editorClampCaret(const std::wstring& t, size_t p) noexcept;
size_t editorPrevCluster(const std::wstring& t, size_t p) noexcept;
size_t editorNextCluster(const std::wstring& t, size_t p) noexcept;
void editorSetScopedIme(HWND hwnd, bool enabled) noexcept;
void editorStartInlineTitle(StudioState& s);
void editorStartInlineSubtitle(StudioState& s);
void editorCommitTitleRename(StudioState& s);
void editorCommitSubtitleEdit(StudioState& s);
void editorCancelInlineEdit(StudioState& s, bool commit);

} // namespace coop::capture_studio
