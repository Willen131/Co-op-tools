// Purpose: Check aligned recording planes and playable MP4 recovery after abrupt exit.
// Entry: testMediaSafety, runOrphanWriterMode
// Layer: L4 capture_studio regression tests
// Ownership: Test-only child processes and files under the regression sandbox.
// Thread: Main test thread, recording workers and competing recovery scans.
// License: GPL-3.0
#pragma once
#include <mferror.h>
#include <numbers>

static void verifyLiveMp4(const fs::path& path, const char* tag) {
    check(fs::is_regular_file(path) && fs::file_size(path) >= 128);
    check(SUCCEEDED(MFStartup(MF_VERSION)));
    struct MfStop { ~MfStop() { MFShutdown(); } } stop;
    ComPtr<IMFAttributes> settings;
    ComPtr<IMFSourceReader> reader;
    ComPtr<IMFMediaType> type, actual;
    constexpr DWORD stream = static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM);
    UINT w = 0, h = 0;
    check(SUCCEEDED(MFCreateAttributes(&settings, 1)));
    check(SUCCEEDED(settings->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE)));
    check(SUCCEEDED(MFCreateSourceReaderFromURL(path.c_str(), settings.Get(), &reader)));
    check(SUCCEEDED(MFCreateMediaType(&type)));
    check(SUCCEEDED(type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video)));
    check(SUCCEEDED(type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32)));
    check(SUCCEEDED(reader->SetCurrentMediaType(stream, nullptr, type.Get())));
    check(SUCCEEDED(reader->GetCurrentMediaType(stream, &actual)));
    check(SUCCEEDED(MFGetAttributeSize(actual.Get(), MF_MT_FRAME_SIZE, &w, &h)));
    check(w == 448 && h == 288);

    int frames = 0, black = 0, moving = 0, markers = 0;
    int low = int(w), high = 0;
    std::vector<BYTE> previous;
    bool ended = false;
    for (int iter = 0; iter < 600; ++iter) {
        DWORD flags = 0;
        LONGLONG ts = 0;
        ComPtr<IMFSample> sample;
        check(SUCCEEDED(reader->ReadSample(stream, 0, nullptr, &flags, &ts, &sample)));
        check((flags & (MF_SOURCE_READERF_ERROR | MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED)) == 0);
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) { ended = true; break; }
        if (!sample) continue;
        ComPtr<IMFMediaBuffer> buffer;
        BYTE* pixels = nullptr;
        DWORD bytes = 0;
        check(SUCCEEDED(sample->ConvertToContiguousBuffer(&buffer)));
        check(SUCCEEDED(buffer->Lock(&pixels, nullptr, &bytes)));
        struct Unlock { IMFMediaBuffer* b; ~Unlock() { b->Unlock(); } } unlock{buffer.Get()};
        check(bytes == w * h * 4);
        int bright = 0, delta = 0, marker = 0, sum = 0;
        for (UINT i = 0; i < bytes; i += 4) {
            const BYTE* p = pixels + i;
            if (int(p[0]) + int(p[1]) + int(p[2]) > 68) ++bright;
            if (!previous.empty() && std::abs(int(previous[i + 2]) - int(p[2])) > 60) ++delta;
            if (p[2] > 180 && p[0] > 140 && p[1] < 90) { ++marker; sum += int((i / 4) % w); }
        }
        if (marker > 120) {
            ++markers;
            low = std::min(low, sum / marker);
            high = std::max(high, sum / marker);
        }
        ++frames;
        if (bright < 128) ++black;
        if (delta >= 80) ++moving;
        previous.assign(pixels, pixels + bytes);
    }
    const int motionPx = high - low;
    std::cout << tag << ": frames=" << frames << " black=" << black << " moving=" << moving
              << " markers=" << markers << " motion_px=" << motionPx
              << " bytes=" << fs::file_size(path) << '\n';
    check(ended && frames >= 30 && black == 0 && moving >= 8 && markers >= 15 && motionPx > 45);
}

static void testPaddedPlanes(const fs::path& root) {
    AlignedBgraPlane plane;
    bool rejected = false;
    try { plane.resize(0, 66); } catch (const StudioException&) { rejected = true; }
    check(rejected);
    for (const auto& [w, h] : {std::pair{394, 66}, std::pair{510, 254}}) {
        plane.resize(w, h);
        check((uintptr_t(plane.data()) & 31) == 0 && plane.stride() == ((4 * w + 31) & ~31));
        const auto* tail = plane.data() + size_t(h) * plane.stride();
        check(std::all_of(tail, tail + 64, [](uint8_t b) { return b == 0; }));
        Recording rec(root / "align", w, h, false);
        Pixels pixels(size_t(w) * h, 0xff229922);
        rec.append(pixels.data(), 0);
        rec.repeat(1);
        rec.append(pixels.data(), 2);
        rec.finish();
        recoverOrphanRecordings(root / "align", root / "active");
        check(!fs::exists(root / "active"));
        for (const int frame : {2, 0, 1}) {
            rec.decodeScaled(frame, w - 4, h - 4, pixels);
            check(pixels.size() == size_t(w - 4) * (h - 4) && ((pixels.back() >> 8) & 255) > 100);
        }
        Edit edit;
        edit.trim(0, 3, 3);
        std::atomic_int progress{};
        const auto path = root / (std::to_string(w) + ".mp4");
        exportClip({}, rec, edit, Format::Mp4, path, progress);
        check(progress == 100 && fs::file_size(path) > 0);
    }
    check(fs::is_empty(root / "align"));
}

constexpr int orphanPairs = 31 * samplesPerFrame;

static void writeOrphanAudio(Recording& rec) {
    // Different tones expose swapped channels and incorrect interleaved-to-planar conversion.
    std::vector<float> samples(orphanPairs * 2);
    for (int i = 0; i < orphanPairs; ++i) {
        const auto phase = std::numbers::pi * i / 32;
        const float gain = 0.25f * float(std::min({i, orphanPairs - i, 256})) / 256;
        samples[2 * i] = gain * float(std::sin(phase));
        samples[2 * i + 1] = gain * float(std::sin(2 * phase));
    }
    rec.sound(0, samples);
}

static void orphanWriter(bool sound) {
    Recording rec(".", 448, 288, sound);
    for (int i = 0; i < 30; ++i) {
        Pixels pixels(448 * 288, 0xff13899b);
        for (int y = 100; y < 160; ++y)
            std::fill_n(pixels.begin() + y * 448 + i * 8, 55, 0xfff70ada);
        rec.append(pixels.data(), i);
    }
    rec.repeat(30);
    if (sound) writeOrphanAudio(rec);
    rec.finish();
    ExitProcess(73); // No stack unwinding or Recording destructor.
}

static void orphanKillWriter() {
    wchar_t eventName[128]{};
    check(GetEnvironmentVariableW(L"COOP_ORPHAN_READY_EVENT", eventName, 128) > 0);
    HANDLE ready = OpenEventW(EVENT_MODIFY_STATE, FALSE, eventName);
    check(ready != nullptr);
    Recording rec(".", 448, 288, true);
    for (int i = 0; i < 36; ++i) {
        Pixels pixels(448 * 288, 0xff13899b);
        for (int y = 100; y < 160; ++y)
            std::fill_n(pixels.begin() + y * 448 + std::min(i, 30) * 8, 55, 0xfff70ada);
        rec.append(pixels.data(), i);
    }
    // Mix loopback (left) and microphone (right) independently without calling rec.finish().
    std::vector<float> loopBuf(orphanPairs * 2, 0.f), micBuf(orphanPairs * 2, 0.f);
    for (int i = 0; i < orphanPairs; ++i) {
        const auto phase = std::numbers::pi * i / 32;
        const float gain = 0.25f * float(std::min({i, orphanPairs - i, 256})) / 256;
        loopBuf[2 * i] = gain * float(std::sin(phase));
        micBuf[2 * i + 1] = gain * float(std::sin(2 * phase));
    }
    rec.mix(0, loopBuf);
    rec.mix(0, micBuf);
    check(SetEvent(ready) != FALSE);
    CloseHandle(ready);
    HANDLE hold = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (hold) { WaitForSingleObject(hold, 15000); CloseHandle(hold); }
    ExitProcess(99);
}

static void orphanEmptyWriter() {
    CaptureJournal empty(".", 448, 288, 30);
    ExitProcess(74);
}

static void runOrphanWriterMode(std::string_view mode) {
    if (mode == "--orphan" || mode == "--orphan-silent") orphanWriter(mode == "--orphan");
    if (mode == "--orphan-kill") orphanKillWriter();
    if (mode == "--orphan-empty") orphanEmptyWriter();
}

static void appendDecodedAudio(IMFSample* sample, std::vector<float>& pcm) {
    ComPtr<IMFMediaBuffer> buffer;
    check(SUCCEEDED(sample->ConvertToContiguousBuffer(&buffer)));
    BYTE* data = nullptr;
    DWORD bytes = 0;
    check(SUCCEEDED(buffer->Lock(&data, nullptr, &bytes)));
    struct Unlock { IMFMediaBuffer* b; ~Unlock() { b->Unlock(); } } unlock{buffer.Get()};
    check(bytes && bytes % (2 * sizeof(float)) == 0);
    const size_t at = pcm.size();
    pcm.resize(at + bytes / sizeof(float));
    memcpy(pcm.data() + at, data, bytes);
}

static void verifyRecoveredSignal(std::span<const float> pcm) {
    const size_t pairs = pcm.size() / 2;
    std::cout << "Recovered AAC 48000 Hz stereo: decoded_pairs=" << pairs
              << " source_pairs=" << orphanPairs << std::endl;
    // MF may retain one AAC-LC priming block and the padded final block.
    constexpr size_t expected = orphanPairs;
    check(pairs >= expected - 1024 && pairs <= expected + 2048);
    for (size_t channel = 0; channel < 2; ++channel) {
        float peak = 0;
        double energy = 0, lag = 0;
        for (size_t i = channel; i < pcm.size(); i += 2) {
            const float x = pcm[i];
            check(std::isfinite(x));
            peak = std::max(peak, std::abs(x));
            energy += double(x) * x;
            if (i >= 64) lag += double(x) * pcm[i - 64];
        }
        const auto rms = std::sqrt(energy / double(pairs));
        std::cout << "channel=" << channel << " peak=" << peak << " rms=" << rms << std::endl;
        check(peak >= 0.22f && peak <= 0.30f && rms > 0.15 && rms < 0.20);
        // A 32-pair lag flips the 750 Hz left channel and preserves the 1500 Hz right.
        check(channel ? lag > 0.95 * energy : lag < -0.95 * energy);
    }
}

static void verifyRecoveredAudio(const fs::path& path, bool sound) {
    constexpr DWORD stream = static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM);
    check(SUCCEEDED(MFStartup(MF_VERSION)));
    struct MfStop { ~MfStop() { MFShutdown(); } } stop;
    ComPtr<IMFSourceReader> reader;
    check(SUCCEEDED(MFCreateSourceReaderFromURL(path.c_str(), nullptr, &reader)));
    ComPtr<IMFMediaType> native, requested, actual;
    const HRESULT hr = reader->GetNativeMediaType(stream, 0, &native);
    if (!sound) {
        check(hr == MF_E_INVALIDSTREAMNUMBER);
        std::cout << "Recovered video-only: no audio stream" << std::endl;
        return;
    }
    GUID subtype{};
    check(SUCCEEDED(hr) && SUCCEEDED(native->GetGUID(MF_MT_SUBTYPE, &subtype)) && subtype == MFAudioFormat_AAC);
    check(SUCCEEDED(reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE)));
    check(SUCCEEDED(reader->SetStreamSelection(stream, TRUE)));
    check(SUCCEEDED(MFCreateMediaType(&requested)));
    check(SUCCEEDED(requested->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio)));
    check(SUCCEEDED(requested->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_Float)));
    check(SUCCEEDED(reader->SetCurrentMediaType(stream, nullptr, requested.Get())));
    check(SUCCEEDED(reader->GetCurrentMediaType(stream, &actual)));
    check(SUCCEEDED(actual->GetGUID(MF_MT_SUBTYPE, &subtype)) && subtype == MFAudioFormat_Float);
    check(MFGetAttributeUINT32(actual.Get(), MF_MT_AUDIO_SAMPLES_PER_SECOND, 0) == 48000);
    check(MFGetAttributeUINT32(actual.Get(), MF_MT_AUDIO_NUM_CHANNELS, 0) == 2);
    check(MFGetAttributeUINT32(actual.Get(), MF_MT_AUDIO_BITS_PER_SAMPLE, 0) == 32);
    std::vector<float> pcm;
    bool ended = false;
    for (int iter = 0; iter < 600 && !ended; ++iter) {
        ComPtr<IMFSample> sample;
        DWORD flags = 0;
        check(SUCCEEDED(reader->ReadSample(stream, 0, nullptr, &flags, nullptr, &sample)));
        check(!(flags & (MF_SOURCE_READERF_ERROR | MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED)));
        if (sample) appendDecodedAudio(sample.Get(), pcm);
        ended = (flags & MF_SOURCE_READERF_ENDOFSTREAM) != 0;
    }
    check(ended);
    verifyRecoveredSignal(pcm);
}

static void verifyRecoveredMovie(const fs::path& path, bool sound) {
    std::ifstream file(path, std::ios::binary);
    const std::string mp4{std::istreambuf_iterator<char>(file), {}};
    file.close();
    const auto moov = mp4.rfind("moov");
    check(moov != mp4.npos && mp4.find("fpcm", moov) == mp4.npos);
    check((mp4.find("mp4a", moov) != mp4.npos) == sound);
    check((mp4.find("soun", moov) != mp4.npos) == sound);
    verifyLiveMp4(path, sound ? "Recovered" : "Recovered video-only");
    verifyRecoveredAudio(path, sound);
}

static void testOrphans(const fs::path& root, bool sound) {
    const auto dir = root / "orphans", out = root / "out";
    fs::create_directories(dir);
    wchar_t exe[32768]{};
    std::wstring command = sound ? L"studio --orphan" : L"studio --orphan-silent";
    check(GetModuleFileNameW(nullptr, exe, 32768));
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    check(CreateProcessW(exe, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, dir.c_str(), &si, &pi));
    CloseHandle(pi.hThread);
    DWORD status{};
    const DWORD wait = WaitForSingleObject(pi.hProcess, 10000);
    if (wait != WAIT_OBJECT_0) TerminateProcess(pi.hProcess, 1);
    const BOOL exited = GetExitCodeProcess(pi.hProcess, &status);
    CloseHandle(pi.hProcess);
    check(wait == WAIT_OBJECT_0 && exited && status == 73);
    fs::path meta;
    for (const auto& entry : fs::directory_iterator(dir)) if (entry.path().extension() == L".meta") meta = entry.path();
    check(!meta.empty());
    std::ofstream(meta, std::ios::app | std::ios::binary) << "tail";
    if (sound) {
        // Simulate an audio callback running ahead of the final journaled video
        // frame. None of this loud tail may reach the recovered AAC stream.
        const auto pcm = fs::path(meta).replace_extension(L".pcm");
        check(fs::file_size(pcm) == size_t(orphanPairs) * 2 * sizeof(float));
        const std::vector<float> surplus(8192, 0.9f);
        std::ofstream tail(pcm, std::ios::app | std::ios::binary);
        tail.write(reinterpret_cast<const char*>(surplus.data()), std::streamsize(surplus.size() * sizeof(float)));
        tail.close();
        check(tail);
    }
    recoverOrphanRecordings(dir, meta); // An invalid output directory must retain the input.
    check(fs::exists(meta) && !fs::exists(out));
    std::jthread second([&] { recoverOrphanRecordings(dir, out); });
    recoverOrphanRecordings(dir, out);
    second.join();
    check(fs::is_empty(dir) && !fs::is_empty(out));
    const auto path = fs::directory_iterator(out)->path();
    check(path.filename().wstring().starts_with(L"Recovered-") && path.extension() == L".mp4");
    check(std::distance(fs::directory_iterator(out), fs::directory_iterator{}) == 1);
    verifyRecoveredMovie(path, sound);
    if (!sound) return;
    std::ofstream(meta) << "corrupt";
    std::ofstream(fs::path(meta).replace_extension(L".h264")) << "damaged";
    const auto strike = fs::path(meta).replace_extension(L".strike");
    recoverOrphanRecordings(dir, out);
    check(fs::exists(meta) && fs::file_size(strike) == 1);
    recoverOrphanRecordings(dir, out);
    check(!fs::exists(meta) && !fs::exists(strike) && fs::exists(dir / "quarantine" / meta.filename()));
}

static void testTerminateRecovery(const fs::path& root) {
    static fs::path sCache, sOut;
    sCache = root / "killed_cache";
    sOut = root / "killed_out";
    fs::create_directories(sCache);
    fs::create_directories(sOut);
    int evSeq = 0;
    auto spawnAndKill = [&](bool appendTornEntry) {
        const std::wstring evName = L"Local\\CoopOrphanKill-" + std::to_wstring(GetCurrentProcessId()) +
                                    L"-" + std::to_wstring(++evSeq);
        HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, evName.c_str());
        check(ready != nullptr);
        check(SetEnvironmentVariableW(L"COOP_ORPHAN_READY_EVENT", evName.c_str()) != FALSE);
        wchar_t exe[32768]{};
        check(GetModuleFileNameW(nullptr, exe, 32768));
        std::wstring command = L"studio --orphan-kill";
        STARTUPINFOW si{sizeof(si)};
        PROCESS_INFORMATION pi{};
        check(CreateProcessW(exe, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                             nullptr, sCache.c_str(), &si, &pi));
        CloseHandle(pi.hThread);
        const DWORD waitReady = WaitForSingleObject(ready, 10000);
        check(TerminateProcess(pi.hProcess, 137) != FALSE);
        const DWORD waitExit = WaitForSingleObject(pi.hProcess, 5000);
        CloseHandle(pi.hProcess);
        CloseHandle(ready);
        SetEnvironmentVariableW(L"COOP_ORPHAN_READY_EVENT", nullptr);
        check(waitReady == WAIT_OBJECT_0 && waitExit == WAIT_OBJECT_0);
        fs::path meta;
        for (const auto& e : fs::directory_iterator(sCache))
            if (e.path().extension() == L".meta") meta = e.path();
        check(!meta.empty());
        if (appendTornEntry) {
            CachePacket torn{};
            torn.frame = 999;
            torn.indexCrc = 0xdeadbeefu;
            std::ofstream outMeta(meta, std::ios::app | std::ios::binary);
            outMeta.write(reinterpret_cast<const char*>(&torn), sizeof torn);
            outMeta.close();
            check(outMeta);
        }
    };
    RecoveryWorker worker;
    auto runCycle = [&] {
        startRecovery(worker, []() -> fs::path { return sCache; },
                      []() -> fs::path { return sOut / L"next.mp4"; });
        if (worker.thread.joinable()) worker.thread.join();
        check(!worker.busy.load());
    };
    // Cycle 1: real TerminateProcess mid-recording + torn trailing CachePacket.
    spawnAndKill(true);
    runCycle();
    check(fs::is_empty(sCache));
    fs::path firstMovie;
    for (const auto& e : fs::directory_iterator(sOut)) firstMovie = e.path();
    check(!firstMovie.empty() && firstMovie.filename().wstring().starts_with(L"Recovered-"));
    verifyRecoveredMovie(firstMovie, true);
    fs::remove(firstMovie);

    // Cycle 2: second HUD open on the same RecoveryWorker recovers a fresh kill AND clears a 0-frame journal.
    {
        wchar_t exe[32768]{};
        check(GetModuleFileNameW(nullptr, exe, 32768));
        std::wstring command = L"studio --orphan-empty";
        STARTUPINFOW si{sizeof(si)};
        PROCESS_INFORMATION pi{};
        check(CreateProcessW(exe, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                             nullptr, sCache.c_str(), &si, &pi));
        CloseHandle(pi.hThread);
        DWORD code{};
        const DWORD waited = WaitForSingleObject(pi.hProcess, 10000);
        if (waited != WAIT_OBJECT_0) TerminateProcess(pi.hProcess, 1);
        const BOOL gotCode = GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hProcess);
        check(waited == WAIT_OBJECT_0 && gotCode && code == 74);
    }
    spawnAndKill(false);
    runCycle();
    check(fs::is_empty(sCache) && !fs::exists(sCache / "quarantine"));
    check(std::distance(fs::directory_iterator(sOut), fs::directory_iterator{}) == 1);
    fs::path secondMovie;
    for (const auto& e : fs::directory_iterator(sOut)) secondMovie = e.path();
    check(!secondMovie.empty() && secondMovie.filename().wstring().starts_with(L"Recovered-"));
    verifyRecoveredMovie(secondMovie, true);
    fs::remove(secondMovie);
}

static void testMediaSafety(const fs::path& root) {
    check(SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)));
    struct ComStop { ~ComStop() { CoUninitialize(); } } stop;
    testPaddedPlanes(root);
    testOrphans(root, true);
    testOrphans(root / "silent", false);
    testTerminateRecovery(root / "killed");
}
