// Purpose: Verify Studio canvas pixels, background controls, aspect ratios and preview output
// Entry: testCanvasControls, checkBackgroundRow
// Layer: L4 tests
// Thread: Studio UI test thread with synchronous preview checks
// Ownership: Caller supplies the editor fixture and its portable sandbox
// License: GPL-3.0
#pragma once

static CanvasImage testCanvasPixels() {
    constexpr uint8_t png[]{137,80,78,71,13,10,26,10,0,0,0,13,73,72,68,82,0,0,0,1,0,0,0,1,8,2,0,0,
        0,144,119,83,222,0,0,0,12,73,68,65,84,120,156,99,248,207,192,0,0,3,1,1,0,201,254,146,239,
        0,0,0,0,73,69,78,68,174,66,96,130};
    const auto red = decodeCanvasPng(png);
    check(red && red->pixels == Pixels(1, 0xffff0000u) && !decodeCanvasPng(std::span(png).first(12)));
    BITMAPINFOHEADER header{sizeof(BITMAPINFOHEADER), 128, -64, 1, 32, BI_RGB};
    std::vector<uint8_t> dib(sizeof(header) + 128 * 64 * 4);
    memcpy(dib.data(), &header, sizeof(header));
    for (int y = 0; y < 64; ++y) for (int x = 0; x < 128; ++x)
        dib[sizeof(header) + (y * 128 + x) * 4] = x < 32 || (x >= 64 && x < 96) ? 255 : 0;
    const auto image = decodeCanvasDib(dib);
    dib.pop_back();
    check(image && image->thumbnail.size() == 4096 && !decodeCanvasDib(dib) && !decodeCanvasPng(dib));
    const auto clear = canvasBackground(image, 64, 64, 0), mid = canvasBackground(image, 64, 64, .5f);
    const auto full = canvasBackground(image, 64, 64, 1);
    check(clear && mid && full && clear->size() == 4096 && mid == canvasBackground(image, 64, 64, .5f));
    check(clear->front() == 0xff000000u && clear->back() == 0xff0000ffu);
    check((*clear)[31] < (*mid)[31] && (*mid)[31] < (*full)[31]);
    Pixels src(64 * 32, 0xffabcdefu), dst;
    project(src, dst, 64, 32, {}, false, 0, {}, 0, 30, 64, 64);
    check(dst[15 * 64] == 0xff0c0c0fu && dst[16 * 64] == src[0] && dst[48 * 64] == 0xff0c0c0fu);
    project(src, dst, 64, 32, {}, true, 0, {}, 0, 30, 64, 64, 1., 1., image, 0);
    const auto sharp = dst;
    project(src, dst, 64, 32, {}, true, 0, {}, 0, 30, 64, 64, 1., 1., image, 1);
    check(sharp[31] != dst[31] && dst[32 * 64 + 32] == src[0]);
    return image;
}

static void clickEditorBox(TestStudio& s, D2D1_RECT_F b) {
    const auto p = studioPoint(s, (b.left + b.right) * .5f, (b.top + b.bottom) * .5f);
    SendMessageW(s.hwnd, WM_LBUTTONDOWN, MK_LBUTTON, p);
    SendMessageW(s.hwnd, WM_LBUTTONUP, 0, p);
}

static void checkBackgroundRow(TestStudio& s) {
    const auto pill = s.swatchBoxes[kNoBackground];
    check(pill.right - pill.left >= 80.f && pill.right - pill.left <= 94.01f);
    float right = pill.right;
    for (int i = 0; i < int(s.swatchBoxes.size()); ++i) {
        if (i == kNoBackground) continue;
        const auto box = s.swatchBoxes[i];
        check(box.left >= right + 2.99f && box.right <= s.popoverBox.right - 10.f);
        check(box.right > box.left && std::abs(box.right - box.left - (box.bottom - box.top)) < .01f);
        right = box.right;
    }
    const auto pt = studioPoint(s, (pill.left + pill.right) * .5f, (pill.top + pill.bottom) * .5f);
    SendMessageW(s.hwnd, WM_MOUSEMOVE, 0, pt);
    check(s.hover >= 0 && s.buttons[s.hover].action == Action::NoBackground);
    const auto full = tr(Sid::BgOriginalFull);
    Microsoft::WRL::ComPtr<IDWriteTextLayout> layout;
    check(SUCCEEDED(s.writer->CreateTextLayout(full.data(), UINT32(full.size()), s.d2dCache.ui11_5.Get(),
                                               2000.f, 28.f, &layout)));
    DWRITE_TEXT_METRICS metrics{};
    check(SUCCEEDED(layout->GetMetrics(&metrics)));
    check(s.buttons[s.hover].label == (metrics.widthIncludingTrailingWhitespace <= 86.f ? full : tr(Sid::BgOriginal)));
}

static void testCanvasControls(TestStudio& s) {
    const auto stamp = editorTimeText(599999, 100);
    const auto tc = stamp + L" / " + stamp;
    check(tc == L"99:59.99 / 99:59.99");
    Microsoft::WRL::ComPtr<IDWriteTextLayout> layout;
    check(SUCCEEDED(s.writer->CreateTextLayout(tc.data(), UINT32(tc.size()), s.d2dCache.mono11_5.Get(),
                                               1024.f, 26.f, &layout)));
    layout->SetReadingDirection(DWRITE_READING_DIRECTION_LEFT_TO_RIGHT);
    DWRITE_TEXT_METRICS metrics{};
    check(SUCCEEDED(layout->GetMetrics(&metrics)) && metrics.lineCount == 1 && metrics.width > 0.f);
    const float width = s.editorWidthDip;
    for (float w : {560.f, 920.f}) {
        s.editorWidthDip = w;
        editorRebuildControls(s);
        check(s.timecodeBox.right - s.timecodeBox.left >= metrics.widthIncludingTrailingWhitespace + 2.f);
        check(s.timecodeBox.right <= s.buttons[23].box().left);
        check(s.clipIslandBox.right <= s.buttons[19].box().left);
        s.paint();
    }
    s.editorWidthDip = width;
    s.edit.customBg = testCanvasPixels();
    s.act(Action::ToggleDrawerCanvas);
    check(s.swatchBoxes.size() == 10);
    const auto original = CurrentAppearance();
    for (auto lang : {"zh", "zh-TW", "fr"}) {
        auto appearanceState = original;
        appearanceState.language = lang;
        PublishAppearance(appearanceState);
        editorRebuildControls(s);
        checkBackgroundRow(s);
        if (currentStudioLang() == StudioLang::ZhCN || currentStudioLang() == StudioLang::ZhTW) {
            check(s.buttons[s.hover].label == tr(Sid::BgOriginalFull));
            check(tr(Sid::BgBlur) == L"背景模糊");
        }
    }
    PublishAppearance(original);
    editorRebuildControls(s);
    checkBackgroundRow(s);
    clickEditorBox(s, s.swatchBoxes[kImageBackground]);
    check(s.customBackgroundActive() && s.blurSliderBox.right > 0);
    auto track = s.blurSliderBox;
    track.left += 86.f;
    track.right -= 44.f;
    clickEditorBox(s, track);
    check(std::abs(s.edit.bgBlur - .5f) < .02f);
    s.previewWorker.drainSync();
    s.onPreviewReady(0);
    Pixels reference;
    Renderer probe;
    probe.render(*s.clip, s.edit, s.playhead, reference, s.displayW, s.displayH);
    check(!reference.empty() && s.display == reference);
    s.paint();
    clickEditorBox(s, s.swatchBoxes[2]);
    check(!s.customBackgroundActive() && s.edit.customBg && s.edit.theme == 2);
    clickEditorBox(s, s.swatchBoxes[kNoBackground]);
    check(!s.edit.canvas && s.edit.customBg && s.edit.theme == 2);
    clickEditorBox(s, s.swatchBoxes[kImageBackground]);
    s.act(Action::ResetCanvas);
    check(!s.edit.canvas && s.edit.customBg && s.blurSliderBox.right == 0.f);
    s.act(Action::Undo);
    check(s.customBackgroundActive() && s.edit.bgBlur > 0.f);
    s.act(Action::ToggleDrawerAspect);
    constexpr std::pair<int,int> sizes[]{{320,180},{320,180},{320,570},{320,320},{320,240},{320,428},{420,180}};
    for (int i = 0; i <= 6; ++i) {
        s.act(Action(int(Action::AspectAuto) + i));
        check(s.edit.aspectMode == i && s.edit.outputDimensions(320,180) == sizes[i]);
    }
    KeyStateGuard keys;
    keys.set(false, false);
    auto key = [&](WPARAM vk) { SendMessageW(s.hwnd, WM_KEYDOWN, vk, 0); };
    auto digits = [&](std::wstring_view text) { for (auto ch : text) SendMessageW(s.hwnd, WM_CHAR, ch, 0); };
    clickEditorBox(s, s.aspectBoxes[0]);
    const auto frame = s.playhead;
    key(VK_SPACE); key(VK_RIGHT); digits(L"16"); key(VK_TAB);
    check(!s.playing && s.playhead == frame && s.aspectFocus == 1);
    digits(L"10"); key(VK_RETURN);
    check(!isTextInputActive(s) && s.edit.aspectMode == 7 && s.edit.outputDimensions(320,180) == std::make_pair(320,200));
    clickEditorBox(s, s.aspectBoxes[0]); digits(L"1365"); key(VK_TAB); digits(L"767"); key(VK_RETURN);
    check(s.edit.outputDimensions(320,180) == std::make_pair(1366,768));
    s.previewWorker.drainSync();
    s.onPreviewReady(0);
    probe.render(*s.clip, s.edit, s.playhead, reference);
    check(s.displayW == 1366 && s.displayH == 768 && s.display == reference);
    clickEditorBox(s, s.aspectBoxes[0]); key(VK_BACK);
    keys.set(true, false); key('Z');
    check(s.aspectFocus == 0 && s.edit.customAspectW == 1365);
    keys.set(false, false); key(VK_ESCAPE);
    check(s.edit.customAspectW == 1365);
    keys.set(true, false); key('Z');
    check(s.edit.customAspectW == 16 && s.edit.customAspectH == 10);
    s.act(Action::ToggleDrawerAspect);
}
