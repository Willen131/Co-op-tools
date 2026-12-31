// Purpose: Synthetic inpainting, style and resource regressions
// Entry: main
// Layer: L4 capture_snip
// Thread: UI thread
// Ownership: session-local resources
// License: GPL-3.0
#include "../src/Overlay.h"
#include "../src/Export.h"
#include "../src/Backend.h"
#include "../src/TextReplaceEngine.h"
#include "../src/MarkupInpaintPipeline.h"
#include "../src/SnipColor.h"
#include <cstring>
#include <objidl.h>
#include <gdiplus.h>
#include <filesystem>
#include <fstream>
#include <cstdio>
using namespace coop::capture_snip;
namespace {
#define CHECK(expr)                                                                                               \
    do {                                                                                                          \
        if (!(expr)) {                                                                                            \
            std::fprintf(stderr, "failure at %d: %s\n", __LINE__, #expr);                                         \
            return 1;                                                                                             \
        }                                                                                                         \
    } while (false)
cv::Mat pixels(Image &im) {
    return {im.h, im.w, CV_8UC4, im.data.data()};
}
bool save(const Image &im, const char *path) {
    auto bytes = encodePng(im);
    std::ofstream out(path, std::ios::binary);
    return bool(out.write(reinterpret_cast<const char *>(bytes.data()), std::streamsize(bytes.size())));
}
Image card() {
    Image image(1000, 620);
    std::fill(image.data.begin(), image.data.end(), 0xfff4f6fa);
    namespace g = Gdiplus;
    g::Bitmap bitmap(image.w, image.h, 4 * image.w, PixelFormat32bppARGB,
                     reinterpret_cast<BYTE *>(image.data.data()));
    g::Graphics canvas(&bitmap);
    canvas.SetTextRenderingHint(g::TextRenderingHintAntiAliasGridFit);
    g::Font font(L"Segoe UI", 36, g::FontStyleBold, g::UnitPixel);
    g::SolidBrush ink(g::Color(0xff174993));
    canvas.DrawString(L"ALPHA", -1, &font, g::PointF(48, 40), &ink);
    canvas.DrawString(L"KEEP", -1, &font, g::PointF(210, 40), &ink);
    return image;
}
bool samePixels(const cv::Mat &a, const cv::Mat &b) {
    if (a.size() != b.size() || a.type() != b.type()) return false;
    for (int y = 0; y < a.rows; ++y)
        if (std::memcmp(a.ptr(y), b.ptr(y), a.cols * a.elemSize())) return false;
    return true;
}
int conversions() {
    struct Conversion { int code, sc, dc; };
    constexpr Conversion cases[] = {{cv::COLOR_BGRA2BGR, 4, 3}, {cv::COLOR_BGR2BGRA, 3, 4},
                                    {cv::COLOR_GRAY2BGR, 1, 3}, {cv::COLOR_BGR2GRAY, 3, 1}};
    cv::RNG random(42);
    int count = 0;
    for (auto [code, sc, dc] : cases)
        for (int depth : {CV_8U, CV_16U, CV_32F})
            for (int w : {1, 2, 7, 8, 15, 16, 17, 31, 32, 33, 63, 64, 65, 255, 512, 1920})
                for (int h : {1, 13, 101}) {
                    const cv::Rect roi(3, 2, w, h);
                    cv::Mat src(h + 5, w + 9, CV_MAKETYPE(depth, sc));
                    cv::Mat dst(src.size(), CV_MAKETYPE(depth, dc));
                    random.fill(src, cv::RNG::UNIFORM, 0, depth == CV_8U ? 256 : depth == CV_16U ? 65536 : 1);
                    random.fill(dst, cv::RNG::UNIFORM, 0, 256);
                    auto expected = dst.clone();
                    cv::cvtColor(src(roi), expected(roi), code);
                    convertSnipColor(src(roi), dst(roi), code);
                    CHECK(samePixels(expected, dst)); // Include the untouched border.
                    cv::Mat a, b;
                    cv::cvtColor(src, a, code);
                    convertSnipColor(src, b, code);
                    CHECK(samePixels(a, b));
                    count += 2;
                }
    std::printf("%d byte comparisons, full images and bordered ROIs passed\n", count);
    for (int type : {CV_8UC2, CV_8UC3, CV_16SC4}) {
        cv::Mat input(8, 9, type), output;
        try {
            convertSnipColor(input, output, cv::COLOR_BGRA2BGR);
            CHECK(false);
        } catch (const cv::Exception &) {
            CHECK(output.empty());
        }
    }
    for (int type : {CV_16UC3, CV_32FC4}) {
        cv::Mat canvas(16, 32, type, cv::Scalar::all(1));
        const auto copy = canvas.clone();
        TextReplaceRenderSpec spec;
        spec.sourceRect = {1, 1, 28, 12};
        spec.newText = L"A";
        CHECK(TextReplaceEngine::renderReplacement(canvas, spec).empty() && samePixels(canvas, copy));
    }
    return 0;
}
int removal() {
    Image base(400, 180);
    for (int y = 0; y < base.h; ++y)
        for (int x = 0; x < base.w; ++x)
            base.row(y)[x] = rgb(24 + f(x) / 12, 35 + f(y) / 12, 44 + f(y) / 12);
    Image input = base;
    const cv::Rect roi(134, 56, 130, 48);
    cv::putText(pixels(input), "OLD", {145, 92}, cv::FONT_HERSHEY_SIMPLEX, 1.2, {214, 224, 230, 255}, 2);
    cv::putText(pixels(input), "NEXT", {273, 92}, cv::FONT_HERSHEY_SIMPLEX, 1.2, {214, 224, 230, 255}, 2);
    Document doc;
    CHECK(doc.apply({Tool::Inpaint, {{134, 56}, {263, 103}}, L"", 0xff00ff00, 16}));
    auto out = render(input, doc.current);
    CHECK(save(input, "gradient-input.png") && save(out, "gradient-result.png"));
    auto err = cv::norm(pixels(out)(roi), pixels(base)(roi), cv::NORM_INF);
    std::printf("gradient max channel error %.0f\n", err);
    CHECK(err <= 2);
    for (int y = 0; y < out.h; ++y)
        for (int x = 0; x < out.w; ++x)
            if (!roi.contains(cv::Point(x, y)))
                CHECK(out.row(y)[x] == input.row(y)[x]);
    cv::Mat split(240, 600, CV_8UC3, cv::Scalar(34, 36, 38));
    split(cv::Rect(300, 0, 300, 240)).setTo(cv::Scalar(225, 230, 235));
    cv::Mat mask = cv::Mat::zeros(split.size(), CV_8UC1);
    mask(cv::Rect(205, 76, 190, 88)).setTo(255);
    split.setTo(cv::Scalar(0, 0, 255), mask);
    CHECK(analyzeInpaintBackground(split, mask).sceneKind != InpaintSceneKind::CleanSolidOrGradient);
    for (bool preview : {true, false}) {
        cv::Mat fixed;
        CHECK(renderFastPyramidTelea(split, mask, 16, preview, fixed));
        CHECK(fixed.at<cv::Vec3b>(120, 230)[2] < 95 && fixed.at<cv::Vec3b>(120, 375)[0] > 180);
        CHECK(cv::norm(fixed, split, cv::NORM_INF, ~mask) == 0);
    }
    cv::Mat gray(split.size(), CV_8UC3, cv::Scalar(45, 45, 45));
    auto ghost = gray.clone();
    for (int x = 205; x < 395; x += 3)
        ghost(cv::Rect(x, 76, 1, 88)).setTo(cv::Scalar(255, 255, 255));
    CHECK(!validateAiInpaintQuality(gray, ghost, mask));
    std::puts("split background, both Telea tiers, ghost rejection passed");
    return 0;
}
ExtractedTextStyle measure(Image &im, const wchar_t *text) {
    auto st = TextReplaceEngine::extractStyle(pixels(im), {42, 30, 156, 75}, {}, text);
    std::printf("font %.1f px weight %d BGR %d %d %d baseline %.1f left %.1f right %.1f\n", st.fontSizePx,
                st.fontWeight, st.textBgr[0], st.textBgr[1], st.textBgr[2], st.baselineY, st.inkLeftX,
                st.inkRightX);
    return st;
}
int replace() {
    auto src = card();
    auto style = measure(src, L"ALPHA");
    CHECK(std::abs(style.fontSizePx - 36) <= 4 && style.fontWeight >= 600);
    CHECK(std::abs(style.textBgr[0] - 147) < 8 && std::abs(style.textBgr[2] - 23) < 8);
    CHECK(save(src, "original.png"));
    Overlay o;
    CHECK(o.open("", src) == coop::Status::Ok && !IsWindowVisible(o.wnd));
    o.mouse(WM_LBUTTONDOWN, {0, 0});
    o.mouse(WM_LBUTTONUP, {999, 619});
    o.change(Tool::TextReplace);
    o.mouse(WM_LBUTTONDOWN, {42, 30});
    o.mouse(WM_MOUSEMOVE, {192, 104});
    o.refresh();
    o.mouse(WM_LBUTTONUP, {197, 104});
    CHECK(o.editing && o.pending);
    auto start = GetTickCount64();
    while (o.glyphs && GetTickCount64() - start < 3000) {
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 100, QS_ALLINPUT);
        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
            DispatchMessageW(&msg);
    }
    CHECK(o.pending && o.editing);
    std::printf("native OCR matched ALPHA: %s\n", o.pending->originalText == L"ALPHA" ? "yes" : "no");
    CHECK(!IsRectEmpty(&o.hud.caret));
    const auto initialCaret = o.hud.caret;
    const auto emptyDraft = o.preview.data;
    o.composing = true;
    o.composition = L"中";
    o.refresh();
    o.key(VK_RETURN);
    CHECK(o.editing && o.pending && o.pending->text.empty() && o.preview.data != emptyDraft);
    o.message(WM_IME_ENDCOMPOSITION, 0, 0);
    CHECK(!o.composing && o.preview.data == emptyDraft);
    for (auto c : std::wstring(L"BETA"))
        o.message(WM_CHAR, c, 0);
    auto preview = o.preview.data;
    CHECK(o.hud.caret.left > initialCaret.left);
    o.key(VK_RETURN);
    CHECK(!o.editing && o.preview.data == preview && preview != src.data);
    CHECK(IsRectEmpty(&o.hud.caret));
    CHECK(save(o.preview, "replacement.png"));
    auto after = measure(o.preview, L"BETA");
    CHECK(std::abs(after.fontSizePx - style.fontSizePx) <= 3 && after.fontWeight >= 600);
    CHECK(std::abs(after.baselineY - style.baselineY) <= 3);
    CHECK(std::abs(after.inkLeftX - style.inkLeftX) <= 2);
    CHECK(std::abs(after.textBgr[0] - 147) < 12 && std::abs(after.textBgr[2] - 23) < 12);
    CHECK(after.inkRightX < style.inkRightX - 8);
    const cv::Rect keep(200, 0, 800, 620);
    CHECK(cv::norm(pixels(src)(keep), pixels(o.preview)(keep), cv::NORM_INF) == 0);
    o.change(Tool::Undo);
    CHECK(o.preview.data == src.data);
    o.change(Tool::Redo);
    CHECK(o.preview.data == preview);
    auto draw = [&] { return o.hud.paint(o.wnd, o.desktop, o.screen, o.selection, &o.preview, false); };
    CHECK(SUCCEEDED(draw()));
    auto first = o.hud.edited;
    o.refresh();
    CHECK(SUCCEEDED(draw()) && first.Get() == o.hud.edited.Get());
    o.hud.monitors[0].dpiX = 192;
    o.hud.monitors[0].dpiY = 144;
    o.message(WM_DPICHANGED, MAKELONG(192, 144), 0);
    CHECK(!o.hud.target && SUCCEEDED(draw()));
    CHECK(o.preview.data == preview && o.hud.panel.right <= o.screen.w);
    for (auto tool : primaryTools) {
        const auto i = size_t(tool);
        auto r = o.hud.buttons[i];
        CHECK(r.bottom <= o.hud.panel.bottom && o.hud.hit({r.left + 1, r.top + 1}) == Tool(i));
    }
    Document longer;
    CHECK(longer.apply({Tool::TextReplace, {{42, 30}, {197, 104}}, L"ALPHABET", 0, 3, L"ALPHA"}));
    auto expanded = render(src, longer.current);
    clearTextCache();
    CHECK(render(src, longer.current).data == expanded.data);
    CHECK(save(expanded, "longer.png"));
    cv::Mat offsets;
    cv::matchTemplate(pixels(expanded), pixels(src)(cv::Rect(210, 40, 103, 50)), offsets, cv::TM_SQDIFF);
    cv::Point location;
    cv::minMaxLoc(offsets, nullptr, nullptr, &location);
    CHECK(location.x > 210 && location.y == 40);
    CHECK(cv::norm(pixels(expanded)(cv::Rect(location.x, 40, 103, 50)), pixels(src)(cv::Rect(210, 40, 103, 50)),
                   cv::NORM_INF) == 0);
    CHECK(longer.undo() && render(src, longer.current).data == src.data);
    o.hud.panel = {};
    o.change(Tool::Inpaint);
    o.mouse(WM_LBUTTONDOWN, {0, 0});
    o.mouse(WM_MOUSEMOVE, {999, 619});
    o.refresh();
    o.mouse(WM_LBUTTONUP, {999, 619});
    CHECK(!o.pending && o.preview.data == preview);
    for (auto tool : {Tool::Text, Tool::Watermark}) {
        o.change(tool);
        o.mouse(WM_LBUTTONDOWN, {430, 160});
        o.mouse(WM_LBUTTONUP, {620, 218});
        CHECK(o.editing && !IsRectEmpty(&o.hud.caret) && o.preview.data == preview);
        o.message(WM_CHAR, L'中', 0);
        const auto draft = o.preview.data;
        CHECK(!IsRectEmpty(&o.hud.caret) && draft != preview);
        CHECK(SUCCEEDED(draw()) && o.preview.data == draft);
        o.key(VK_RETURN);
        CHECK(!o.editing && IsRectEmpty(&o.hud.caret) && o.preview.data == draft);
        o.change(Tool::Undo);
        CHECK(o.preview.data == preview);
    }
    auto tiny = pixels(src)(cv::Rect(10, 10, 12, 12));
    tiny.at<cv::Vec4b>(3, 3) = {0, 0, 0, 255};
    auto one = TextReplaceEngine::extractStyle(tiny, {3, 3, 1, 1}, {}, L"");
    CHECK(one.textBgr[0] == 0);
    std::puts("glyph match, neighbor protection, preview, 192/144 DPI, D2D reuse, sparse ink passed");
    return 0;
}
int staging() {
    DeviceRelease release;
    CHECK(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
                                      &release.device, nullptr, nullptr)));
    ReadbackPool pool;
    for (int i = 0; i < 8; ++i) {
        Image image(20 + i / 2, 16);
        D3D11_TEXTURE2D_DESC d{};
        d.Width = image.w;
        d.Height = image.h;
        d.ArraySize = d.MipLevels = d.SampleDesc.Count = 1;
        d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        std::fill(image.data.begin(), image.data.end(), 0xff123450u + unsigned(i));
        D3D11_SUBRESOURCE_DATA init{image.data.data(), UINT(image.w * 4), 0};
        ComPtr<ID3D11Texture2D> tex;
        CHECK(SUCCEEDED(release.device->CreateTexture2D(&d, &init, &tex)));
        Image result(image.w, image.h);
        CHECK(readTexture(tex.Get(), result, image.bounds(), DXGI_MODE_ROTATION_IDENTITY, 0, &pool));
        CHECK(result.data == image.data && pool.count() == std::min<size_t>(3, 1 + i / 2));
    }
    std::puts("WARP staging reuse and eviction passed");
    return 0;
}
} // namespace
int main() {
    CHECK(std::filesystem::is_regular_file("portable.flag"));
    Overlay host;
    CHECK(host.open("", Image(64, 64)) == coop::Status::Ok);
    CHECK(!host.graphics);
    host.ensureGraphics(); // card() uses GDI+ directly.
    CHECK(!conversions());
    CHECK(!removal());
    CHECK(!replace());
    CHECK(!staging());
    return 0;
}
