// Purpose: Acrylic glass material, Win11/Win10 backdrop, theme sync, controls, Toast HUD, confirm dialog, and HUD i18n.
// Entry: coop::ui_d2d::ApplyWindowAcrylic, AcrylicSurface, AcrylicToastHud, ShowAcrylicConfirm, PublishAppearance.
// Layer: L2 libs/ui_d2d
// Thread: Token, i18n, AppearanceHub, and ToastHud calls are thread-safe; D2D/HWND rendering is UI-Thread affine.
// Ownership: RAII wrappers (ComPtr, unique_ptr, subscription handles); zero bare Release().
// License: GPL-3.0
#pragma once

#include <Windows.h>
#include <d2d1.h>
#include <dwrite.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "coop/ui_d2d/DynamicPillLayout.h"
#include "coop/ui_d2d/HudAvoidanceEngine.h"
#include "coop/ui_d2d/IconRegistry.h"
#include "coop/ui_d2d/NoiseBrush.h"
#include "coop/ui_d2d/SvgPathGeometry.h"
#include "coop/ui_d2d/ThemeTokens.h"

namespace coop::ui_d2d {

enum class BackdropMode : uint8_t {
    Auto = 0,
    Win11Acrylic = 1,
    Win10Fallback = 2,
    LayeredTranslucent = 3,
};

enum class WindowsBackdropTier : uint8_t {
    LayeredTranslucent = 0,
    Win10AccentAcrylic = 1,
    Win11DwmAcrylic = 2,
};

enum class WindowCornerStyle : uint8_t {
    Default = 0,
    None = 1,
    Round = 2,
    RoundSmall = 3,
};

enum class SelectedBarEdge : uint8_t {
    Bottom = 0,
    Left = 1,
    Top = 2,
    Right = 3,
};

enum class GhostButtonState : uint8_t {
    Normal = 0,
    Hovered = 1,
    Pressed = 2,
    Selected = 3,
    SelectedHovered = 4,
    Disabled = 5,
    Primary = 6,
    PrimaryHovered = 7,
    PrimaryPressed = 8,
};

enum class ToastTone : uint8_t {
    Accent = 0,
    Info = 1,
    Success = 2,
    Warning = 3,
    Error = 4,
};

struct AcrylicMaterial {
    ThemeAccent accent;
    ResolvedThemeMode mode;
    D2D1_COLOR_F tint;
    D2D1_COLOR_F tintWin10Fallback;
    D2D1_COLOR_F outerBorder;
    D2D1_COLOR_F innerRim;
    D2D1_COLOR_F separator;
    D2D1_COLOR_F hoverFill;
    D2D1_COLOR_F pressFill;
    D2D1_COLOR_F selectedFill;
    D2D1_COLOR_F selectedBar;
    D2D1_COLOR_F primaryFill;
    D2D1_COLOR_F primaryHoverFill;
    D2D1_COLOR_F primaryPressFill;
    D2D1_COLOR_F primaryText;
    D2D1_COLOR_F dangerFill;
    D2D1_COLOR_F dangerHoverFill;
    D2D1_COLOR_F dangerPressFill;
    D2D1_COLOR_F dangerText;
    D2D1_COLOR_F text;
    D2D1_COLOR_F textSecondary;
    D2D1_COLOR_F textMuted;
    D2D1_COLOR_F accentColor;
    D2D1_COLOR_F keycapBg;
    D2D1_COLOR_F keycapBorder;
    D2D1_COLOR_F keycapText;
    D2D1_COLOR_F shadowNear;
    D2D1_COLOR_F shadowFar;
    float cornerRadiusDip;
    float controlRadiusDip;
    float borderWidthDip;
    float separatorWidthDip;
    float selectedBarWidthDip;
    float selectedBarHeightDip;
    float noiseOpacity;
};

[[nodiscard]] const AcrylicMaterial& GetAcrylicMaterial(
    ThemeAccent accent, ResolvedThemeMode mode) noexcept;
[[nodiscard]] const AcrylicMaterial& GetAcrylicMaterial(
    ThemeAccent accent, ThemeMode mode, bool systemPrefersDark) noexcept;
[[nodiscard]] const AcrylicMaterial& GetAcrylicMaterial(const ThemeTokens& tokens) noexcept;
[[nodiscard]] D2D1_COLOR_F GetToastDotColor(const AcrylicMaterial& mat, ToastTone tone) noexcept;

struct AppearanceState {
    ThemeAccent accent = ThemeAccent::Clay;
    ThemeMode mode = ThemeMode::System;
    ResolvedThemeMode resolvedMode = ResolvedThemeMode::Light;
    std::string language = "zh";
    uint64_t generation = 0;
};

[[nodiscard]] bool QuerySystemDarkMode() noexcept;
[[nodiscard]] bool IsHighContrastActive() noexcept;
[[nodiscard]] AcrylicMaterial GetHudWindowMaterial(const AppearanceState& appearance) noexcept;
[[nodiscard]] bool ParseAppearanceLine(
    std::string_view line,
    AppearanceState* outState,
    bool systemPrefersDark = QuerySystemDarkMode()) noexcept;
[[nodiscard]] std::string FormatAppearanceLine(const AppearanceState& state);
[[nodiscard]] bool ReadAppearanceFile(
    const std::wstring& filePath, AppearanceState* outState) noexcept;
[[nodiscard]] bool WriteAppearanceFileAtomic(
    const std::wstring& filePath, const AppearanceState& state) noexcept;

[[nodiscard]] AppearanceState CurrentAppearance() noexcept;
[[nodiscard]] const ThemeTokens& CurrentThemeTokens() noexcept;
[[nodiscard]] const AcrylicMaterial& CurrentAcrylicMaterial() noexcept;
uint64_t PublishAppearance(const AppearanceState& state) noexcept;
uint64_t PublishAppearanceLine(std::string_view line) noexcept;
bool SyncAppearanceFromFile(const std::wstring& filePath) noexcept;
bool RefreshSystemThemeIfNeeded() noexcept;

using AppearanceCallback = std::function<void(const AppearanceState&)>;

class AppearanceSubscription {
public:
    AppearanceSubscription() noexcept = default;
    explicit AppearanceSubscription(uint64_t id) noexcept : id_(id) {}
    ~AppearanceSubscription();
    AppearanceSubscription(const AppearanceSubscription&) = delete;
    AppearanceSubscription& operator=(const AppearanceSubscription&) = delete;
    AppearanceSubscription(AppearanceSubscription&& other) noexcept;
    AppearanceSubscription& operator=(AppearanceSubscription&& other) noexcept;

    void Reset() noexcept;
    [[nodiscard]] explicit operator bool() const noexcept { return id_ != 0; }

private:
    uint64_t id_ = 0;
};

[[nodiscard]] AppearanceSubscription SubscribeAppearance(AppearanceCallback cb);
[[nodiscard]] AppearanceSubscription SubscribeAppearanceWindow(HWND hwnd, UINT messageId);

class AppearanceFileWatcher {
public:
    AppearanceFileWatcher();
    ~AppearanceFileWatcher();
    AppearanceFileWatcher(const AppearanceFileWatcher&) = delete;
    AppearanceFileWatcher& operator=(const AppearanceFileWatcher&) = delete;

    bool Start(const std::wstring& filePath, bool syncImmediately = true);
    void Stop() noexcept;
    [[nodiscard]] bool IsRunning() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

[[nodiscard]] uint32_t QueryWindowsBuildNumber() noexcept;
[[nodiscard]] WindowsBackdropTier DetectDefaultBackdropTier() noexcept;

struct AcrylicWindowOptions {
    ResolvedThemeMode mode = ResolvedThemeMode::Dark;
    BackdropMode backdrop = BackdropMode::Auto;
    WindowCornerStyle corners = WindowCornerStyle::Round;
    bool extendFrameIntoClient = true;
    bool enableLayeredFallback = true;
};

struct AcrylicApplyResult {
    WindowsBackdropTier activeTier = WindowsBackdropTier::LayeredTranslucent;
    HRESULT dwmHr = S_OK;
    uint32_t osBuildNumber = 0;
    bool dwmBackdropApplied = false;
    bool win10AccentApplied = false;
    bool layeredFallbackActive = false;
    bool simulatedWin10Fallback = false;
};

AcrylicApplyResult ApplyWindowAcrylic(HWND hwnd, const AcrylicWindowOptions& options) noexcept;

// Request a cache trim on each live composition surface's owning UI thread.
void TrimGraphicsMemory() noexcept;

class AcrylicSurface {
public:
    AcrylicSurface();
    ~AcrylicSurface();
    AcrylicSurface(const AcrylicSurface&) = delete;
    AcrylicSurface& operator=(const AcrylicSurface&) = delete;

    [[nodiscard]] HRESULT Initialize(
        HWND hwnd,
        uint32_t widthPx,
        uint32_t heightPx,
        const AcrylicWindowOptions& options = {}) noexcept;
    [[nodiscard]] HRESULT Resize(uint32_t widthPx, uint32_t heightPx) noexcept;
    [[nodiscard]] HRESULT UpdateTheme(const AcrylicWindowOptions& options) noexcept;
    [[nodiscard]] HRESULT BeginDraw(ID2D1RenderTarget** outRenderTarget) noexcept;
    // Visible proof redraw only: request a real full-refresh flip on this frame.
    [[nodiscard]] HRESULT EndDraw(const POINT* windowPosPx = nullptr, BYTE masterAlpha = 255,
                                  bool confirmVisible = false) noexcept;
    // Hidden warmup only: flush D2D/DirectWrite pipeline without queuing a hidden Present.
    [[nodiscard]] HRESULT EndDrawWarmup() noexcept;
    // UI thread: successful flip/commit or layered update; not proof of visibility.
    [[nodiscard]] bool HasSubmittedFrame() const noexcept;
    // UI thread, diagnostic only. Zero presentId identifies UpdateLayeredWindow.
    // A completed commit alone does not establish presentation.
    [[nodiscard]] HRESULT WaitForSubmission(uint32_t* presentId) const noexcept;
    // UI thread: re-attach visual and root on a visible DComp surface if DWM dropped flip stats.
    [[nodiscard]] HRESULT RebindComposition() const noexcept;
    // S_OK iff the real swap-chain statistics identify this exact present.
    // S_FALSE is not presented/current yet; failed HRESULTs are preserved.
    [[nodiscard]] HRESULT CheckPresentation(uint32_t presentId, uint32_t* refresh,
                                            uint32_t* actualCount = nullptr,
                                            bool allowCoalescedHidden = false) const noexcept;
    [[nodiscard]] bool Presented(uint32_t presentId, uint32_t* refresh) const noexcept;
    [[nodiscard]] bool ReadbackLastFrameBgra(
        std::vector<uint8_t>* outPixels, uint32_t* outWidth, uint32_t* outHeight) const;
    // Owner thread only. Keeps the last frame available for diagnostic readback.
    void TrimGraphicsMemory() noexcept;
    // Opt in for transient panels only. No mouse capture, focus change or nested loop.
    // WM_SHOWWINDOW/SW_HIDE reports dismissal to the host.
    [[nodiscard]] bool SetDismissOnOutsideClick(bool enabled) noexcept;
    // Hosts with an existing input dispatcher may forward screen coordinates here.
    // Operates only on opted-in, visible panels on this UI thread.
    static void NotifyPointerDown(POINT screenPx) noexcept;
    // Detach the calling thread's outside-click hook before window teardown.
    static void UnhookOutside() noexcept;
    void Reset() noexcept;

    [[nodiscard]] bool IsInitialized() const noexcept;
    [[nodiscard]] WindowsBackdropTier ActiveTier() const noexcept;
    [[nodiscard]] const AcrylicApplyResult& LastApplyResult() const noexcept;
    [[nodiscard]] ID2D1Factory* D2DFactory() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

[[nodiscard]] HRESULT DrawAcrylicPanel(
    ID2D1RenderTarget* rt,
    D2D1_RECT_F rectDip,
    const AcrylicMaterial& mat,
    float radiusDip = -1.0f,
    PaperNoiseBrush* optionalNoise = nullptr,
    bool drawSoftShadow = true,
    bool useWin10Tint = false) noexcept;

[[nodiscard]] HRESULT DrawAcrylicSeparator(
    ID2D1RenderTarget* rt,
    D2D1_RECT_F slotRectDip,
    bool vertical,
    const AcrylicMaterial& mat,
    float insetDip = 6.0f) noexcept;

struct GhostButtonSpec {
    std::optional<IconId> icon;
    std::wstring_view label;
    float iconSizeDip = 16.0f;
    float fontSizeDip = 12.5f;
    SelectedBarEdge selectedBarEdge = SelectedBarEdge::Bottom;
    bool focused = false;
    std::optional<D2D1_COLOR_F> iconTintOverride;
};

[[nodiscard]] HRESULT DrawGhostIconButton(
    ID2D1RenderTarget* rt,
    IDWriteFactory* dwrite,
    SvgIconCache* iconCache,
    D2D1_RECT_F rectDip,
    const GhostButtonSpec& spec,
    const AcrylicMaterial& mat,
    const ThemeTokens& theme,
    GhostButtonState state = GhostButtonState::Normal) noexcept;

struct TooltipSpec {
    std::wstring_view label;
    std::wstring_view shortcut;
    RectF anchorRectPx{};
    RectF toolbarRectPx{};
    std::optional<RectF> secondaryObstaclePx;
    RectF viewportRectPx{};
    float dpiScale = 1.0f;
    bool isVerticalToolbar = false;
};

struct TooltipLayout {
    RectF windowRectPx{};
    D2D1_RECT_F panelRectDip{};
    D2D1_RECT_F labelRectDip{};
    std::vector<KeycapMetrics> keycaps;
    float widthDip = 0.0f;
    float heightDip = 0.0f;
    float shadowMarginDip = 8.0f;
    float dpiScale = 1.0f;
    bool placedAbove = false;
    bool placedLeft = false;
    bool overlapsAnchor = false;
    bool overlapsToolbar = false;
};

[[nodiscard]] HRESULT ComputeExternalTooltipLayout(
    IDWriteFactory* dwrite,
    const TooltipSpec& spec,
    const ThemeTokens& theme,
    TooltipLayout* outLayout) noexcept;

[[nodiscard]] HRESULT DrawAcrylicTooltip(
    ID2D1RenderTarget* rt,
    IDWriteFactory* dwrite,
    const TooltipSpec& spec,
    const TooltipLayout& layout,
    const AcrylicMaterial& mat,
    const ThemeTokens& theme,
    bool useWin10Tint = false) noexcept;

class AcrylicTooltipWindow {
public:
    AcrylicTooltipWindow();
    ~AcrylicTooltipWindow();
    AcrylicTooltipWindow(const AcrylicTooltipWindow&) = delete;
    AcrylicTooltipWindow& operator=(const AcrylicTooltipWindow&) = delete;

    bool Initialize(HINSTANCE hInstance = nullptr) noexcept;
    void Shutdown() noexcept;
    bool Show(const TooltipSpec& spec) noexcept;
    bool ShowDeferred(const TooltipSpec& spec, uint32_t delayMs = 280) noexcept;
    void Hide() noexcept;
    [[nodiscard]] bool IsInitialized() const noexcept;
    [[nodiscard]] bool IsVisible() const noexcept;
    [[nodiscard]] HWND Hwnd() const noexcept;
    void SetBackdropMode(BackdropMode mode) noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

[[nodiscard]] std::string NormalizeHudLanguageCode(std::string_view rawCode);
[[nodiscard]] bool IsRtlHudLanguage(std::string_view langCode) noexcept;
[[nodiscard]] std::span<const std::string_view> SupportedHudLanguageCodes() noexcept;
[[nodiscard]] std::span<const std::string_view> CanonicalHudI18nKeys() noexcept;
void SetHudI18nDirectory(const std::wstring& dirPath);
[[nodiscard]] std::wstring GetHudI18nDirectory();
[[nodiscard]] std::wstring ResolveHudText(
    std::string_view key, std::string_view languageOverride = {});
[[nodiscard]] std::wstring FormatHudText(
    std::string_view key,
    std::span<const std::wstring_view> args,
    std::string_view languageOverride = {});
void ReloadHudI18nCache() noexcept;

struct ToastOptions {
    ToastTone tone = ToastTone::Accent;
    uint32_t holdDurationMs = 1400;
    uint32_t fadeOutDurationMs = 220;
    uint32_t fadeInDurationMs = 90;
    std::optional<PointF> anchorScreenPx;
    BackdropMode backdrop = BackdropMode::Auto;
    std::optional<uint32_t> dotSrgb; // 0xRRGGBB overrides a literal #RRGGBB preview or tone color.
};

struct ToastCapsuleMetrics {
    float widthDip = 0.0f;
    float heightDip = 0.0f;
    float windowWidthDip = 0.0f;
    float windowHeightDip = 0.0f;
    D2D1_RECT_F panelRectDip{};
    D2D1_RECT_F dotRectDip{};
    D2D1_RECT_F textRectDip{};
    float shadowMarginDip = 10.0f;
    uint32_t lineCount = 1;
    bool trimmed = false;
};

[[nodiscard]] std::wstring StripToastStatusPrefix(std::wstring_view text);

[[nodiscard]] HRESULT MeasureToastCapsule(
    IDWriteFactory* dwrite,
    std::wstring_view text,
    const ThemeTokens& theme,
    float dpiScale,
    float maxWidthDip,
    ToastCapsuleMetrics* outMetrics) noexcept;

[[nodiscard]] HRESULT DrawToastCapsule(
    ID2D1RenderTarget* rt,
    IDWriteFactory* dwrite,
    std::wstring_view text,
    const ToastCapsuleMetrics& metrics,
    const AcrylicMaterial& mat,
    const ThemeTokens& theme,
    ToastTone tone,
    float opacity = 1.0f,
    bool useWin10Tint = false) noexcept;

[[nodiscard]] HRESULT DrawToastCapsule(
    ID2D1RenderTarget* rt,
    IDWriteFactory* dwrite,
    std::wstring_view text,
    const ToastCapsuleMetrics& metrics,
    const AcrylicMaterial& mat,
    const ThemeTokens& theme,
    const ToastOptions& options,
    float opacity,
    bool useWin10Tint) noexcept;

class AcrylicToastHud {
public:
    AcrylicToastHud();
    ~AcrylicToastHud();
    AcrylicToastHud(const AcrylicToastHud&) = delete;
    AcrylicToastHud& operator=(const AcrylicToastHud&) = delete;

    bool Initialize(HINSTANCE hInstance = nullptr) noexcept;
    bool InitializeDedicatedThread(HINSTANCE hInstance = nullptr) noexcept;
    void Shutdown() noexcept;
    // The first Show/ShowKey without Initialize starts a dedicated UI thread.
    bool Show(std::wstring_view text, const ToastOptions& options = {}) noexcept;
    bool ShowKey(
        std::string_view i18nKey,
        const ToastOptions& options = {},
        std::span<const std::wstring_view> args = {}) noexcept;
    void Hide() noexcept;

    [[nodiscard]] bool IsVisible() const noexcept;
    [[nodiscard]] bool HasActiveTimer() const noexcept;
    [[nodiscard]] HWND Hwnd() const noexcept;
    [[nodiscard]] DWORD WindowExStyle() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

[[nodiscard]] AcrylicToastHud& GlobalToastHud() noexcept;
bool ShowGlobalToast(std::wstring_view text, const ToastOptions& options = {}) noexcept;
bool ShowGlobalToastKey(
    std::string_view i18nKey,
    const ToastOptions& options = {},
    std::span<const std::wstring_view> args = {}) noexcept;

struct ConfirmDetailRow {
    std::wstring label;
    std::wstring value;
};

struct AcrylicConfirmRequest {
    HWND ownerHwnd = nullptr;
    std::wstring title;
    std::wstring message;
    std::vector<ConfirmDetailRow> details;
    std::wstring confirmLabel;
    std::wstring cancelLabel;
    std::optional<IconId> icon;
    bool destructive = true;
    bool cancelOnDeactivate = false;
    BackdropMode backdrop = BackdropMode::Auto;
    std::function<bool()> revalidateBeforeConfirm;
};

enum class AcrylicConfirmResult : uint8_t {
    Cancelled = 0,
    Confirmed = 1,
    RevalidationFailed = 2,
    Error = 3,
};

enum class ConfirmFocusTarget : uint8_t {
    Cancel = 0,
    Confirm = 1,
};

struct ConfirmDialogLayout {
    float widthDip = 0.0f;
    float heightDip = 0.0f;
    D2D1_RECT_F iconRectDip{};
    D2D1_RECT_F titleRectDip{};
    D2D1_RECT_F messageRectDip{};
    D2D1_RECT_F detailsBoxDip{};
    D2D1_RECT_F cancelButtonDip{};
    D2D1_RECT_F confirmButtonDip{};
};

class AcrylicConfirmState {
public:
    explicit AcrylicConfirmState(std::function<bool()> revalidate = {}) noexcept;

    [[nodiscard]] ConfirmFocusTarget Focus() const noexcept { return focus_; }
    [[nodiscard]] std::optional<AcrylicConfirmResult> Outcome() const noexcept { return outcome_; }
    void SetHovered(std::optional<ConfirmFocusTarget> target) noexcept { hovered_ = target; }
    [[nodiscard]] std::optional<ConfirmFocusTarget> Hovered() const noexcept { return hovered_; }

    void OnKeyDown(UINT vk) noexcept;
    void OnClick(ConfirmFocusTarget target) noexcept;
    void OnCancelRequested() noexcept;

private:
    void TryCommitConfirm() noexcept;

    ConfirmFocusTarget focus_ = ConfirmFocusTarget::Cancel;
    std::optional<ConfirmFocusTarget> hovered_;
    std::optional<AcrylicConfirmResult> outcome_;
    std::function<bool()> revalidate_;
};

[[nodiscard]] HRESULT MeasureConfirmDialog(
    IDWriteFactory* dwrite,
    const AcrylicConfirmRequest& req,
    const ThemeTokens& theme,
    float dpiScale,
    ConfirmDialogLayout* outLayout) noexcept;

[[nodiscard]] HRESULT DrawConfirmDialog(
    ID2D1RenderTarget* rt,
    IDWriteFactory* dwrite,
    SvgIconCache* iconCache,
    const AcrylicConfirmRequest& req,
    const ConfirmDialogLayout& layout,
    const AcrylicConfirmState& state,
    const AcrylicMaterial& mat,
    const ThemeTokens& theme,
    bool useWin10Tint = false) noexcept;

[[nodiscard]] AcrylicConfirmResult ShowAcrylicConfirm(
    const AcrylicConfirmRequest& request) noexcept;

} // namespace coop::ui_d2d
