// Purpose: Bound SIMD access and retain interrupted Studio recordings
// Entry: AlignedBgraPlane, MediaFile, CaptureJournal, recoverOrphanRecordings
// Layer: L4 capture_studio
// Ownership: Active writers own their cache until normal destruction
// Thread: Exclusive sessions, serialized index writer and independent recovery
// License: GPL-3.0
#include "media_safety.h"
#include <objbase.h>
#include <algorithm>
#include <cstring>
extern "C" {
#include <libavutil/crc.h>
}

namespace coop::capture_studio {
void AlignedBgraPlane::resize(int w, int h) {
    if (w <= 0 || h <= 0 || w > 16384 || h > 16384)
        throw StudioException(StudioError::InvalidDimensions, "dimensions");
    if (width == w && height == h && storage) return;
    const int pitch = (w * 4 + 31) & ~31;
    const size_t bytes = size_t(pitch) * h + 64;
    auto* buffer = static_cast<uint8_t*>(_aligned_malloc(bytes, 32));
    if (!buffer) throw std::bad_alloc();
    memset(buffer, 0, bytes);
    storage.reset(buffer);
    width = w;
    height = h;
    strideBytes = pitch;
}
void AlignedBgraPlane::copyFrom(const uint32_t* pixels) {
    if (!pixels || !storage) throw std::invalid_argument("empty BGRA input");
    for (int y = 0; y < height; ++y)
        memcpy(data() + size_t(y) * strideBytes, pixels + size_t(y) * width, size_t(width) * 4);
}
void AlignedBgraPlane::copyTo(Pixels& pixels) const {
    if (!storage) throw std::invalid_argument("empty BGRA output");
    pixels.resize(size_t(width) * height);
    for (int y = 0; y < height; ++y)
        memcpy(pixels.data() + size_t(y) * width, data() + size_t(y) * strideBytes, size_t(width) * 4);
}

namespace {
fs::path uniqueName(const fs::path& dir, const wchar_t* ext) {
    GUID id{};
    wchar_t name[48]{};
    if (FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, name, 48))
        throw std::runtime_error("GUID");
    return dir / (std::wstring(L"CoopStudio-") + name + ext);
}
fs::path sibling(fs::path path, const wchar_t* extension) {
    return path.replace_extension(extension);
}
fs::path winPath(const fs::path& path) {
    const auto& s = path.native();
    if (s.size() < 248 || s.starts_with(L"\\\\?\\") || !path.is_absolute()) return path;
    auto norm = path.lexically_normal().native();
    if (norm.starts_with(L"\\\\")) return fs::path(L"\\\\?\\UNC\\" + norm.substr(2));
    return fs::path(L"\\\\?\\" + norm);
}
}
[[noreturn]] void mediaIoError(DWORD err, const char* what) {
    StudioError code = StudioError::Unknown;
    if (err == ERROR_DISK_FULL || err == ERROR_HANDLE_DISK_FULL) code = StudioError::DiskFull;
    else if (err == ERROR_SHARING_VIOLATION || err == ERROR_LOCK_VIOLATION) code = StudioError::DestinationLocked;
    else if (err == ERROR_ACCESS_DENIED || err == ERROR_WRITE_PROTECT ||
             err == ERROR_PATH_NOT_FOUND || err == ERROR_INVALID_NAME) code = StudioError::AccessDenied;
    else if (err == ERROR_ALREADY_EXISTS || err == ERROR_FILE_EXISTS) code = StudioError::DestinationExists;
    throw StudioException(code, what, err, 0);
}

MediaFile::MediaFile(const fs::path& dir, const wchar_t* ext) : MediaFile(uniqueName(dir, ext), Mode::Export) {}
MediaFile::MediaFile(fs::path name, Mode mode) : path(std::move(name)) {
    const auto access = mode == Mode::Read ? GENERIC_READ : GENERIC_READ | GENERIC_WRITE;
    const auto create = mode == Mode::Read ? OPEN_EXISTING : mode == Mode::Strike ? OPEN_ALWAYS : CREATE_NEW;
    const auto openPath = winPath(path);
    handle = CreateFileW(openPath.c_str(), access, 0, nullptr, create, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (handle == INVALID_HANDLE_VALUE) mediaIoError(GetLastError(), "CreateFile");
    if (mode == Mode::Strike || mode == Mode::Read) {
        BY_HANDLE_FILE_INFORMATION info{};
        if (!GetFileInformationByHandle(handle, &info)) {
            const DWORD error = GetLastError();
            discard();
            mediaIoError(error, "cache file attributes");
        }
        if (info.nNumberOfLinks != 1 || (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY))) {
            discard();
            throw std::runtime_error("unexpected cache link");
        }
    }
    removeOnClose = mode == Mode::Cache;
}
MediaFile::~MediaFile() {
    discard();
    if (removeOnClose) DeleteFileW(winPath(path).c_str());
}
void MediaFile::discard() noexcept {
    if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle);
    handle = INVALID_HANDLE_VALUE;
}
void MediaFile::flush() {
    if (!FlushFileBuffers(handle)) {
        lastError = GetLastError();
        mediaIoError(lastError, "Flush");
    }
}
void MediaFile::flushAndClose() {
    flush();
    if (!CloseHandle(handle)) mediaIoError(GetLastError(), "Close");
    handle = INVALID_HANDLE_VALUE;
}
void MediaFile::commit(const fs::path& output, bool allowOverwrite, std::stop_token stop) {
    flushAndClose();
    const DWORD flags = MOVEFILE_WRITE_THROUGH | (allowOverwrite ? MOVEFILE_REPLACE_EXISTING : 0u);
    const auto srcPath = winPath(path);
    const auto dstPath = winPath(output);
    if (stop.stop_requested()) throw StudioException(StudioError::Cancelled,"cancelled");
    if (MoveFileExW(srcPath.c_str(), dstPath.c_str(), flags) != 0) return;
    DWORD err = GetLastError();
    if (err == ERROR_NOT_SAME_DEVICE) {
        // Only enter the cleanup scope after CREATE_NEW proves ownership.
        MediaFile staged(output.parent_path(),L".part");
        const auto stagedPath = winPath(staged.path);
        try {
            handle=CreateFileW(srcPath.c_str(),GENERIC_READ,0,nullptr,OPEN_EXISTING,
                               FILE_FLAG_SEQUENTIAL_SCAN,nullptr);
            if (handle==INVALID_HANDLE_VALUE) mediaIoError(GetLastError(),"Open export");
            std::vector<unsigned char> buffer(256*1024);
            for (;;) {
                if (stop.stop_requested()) throw StudioException(StudioError::Cancelled,"cancelled");
                DWORD bytes=0;
                if (!ReadFile(handle,buffer.data(),DWORD(buffer.size()),&bytes,nullptr))
                    mediaIoError(GetLastError(),"Read export");
                if (!bytes) break;
                staged.write(buffer.data(),bytes);
            }
            discard();
            staged.flushAndClose();
            if (stop.stop_requested()) throw StudioException(StudioError::Cancelled,"cancelled");
            if (!MoveFileExW(stagedPath.c_str(),dstPath.c_str(),flags))
                mediaIoError(GetLastError(),"Destination exists or inaccessible");
        } catch (...) {
            staged.discard();
            DeleteFileW(stagedPath.c_str());
            throw;
        }
        DeleteFileW(srcPath.c_str());
        return;
    }
    lastError = err;
    mediaIoError(err, "Destination exists or inaccessible");
}
int64_t MediaFile::seek(int64_t pos, DWORD from) {
    LARGE_INTEGER offset{}, result{};
    offset.QuadPart = pos;
    if (!SetFilePointerEx(handle, offset, &result, from)) {
        lastError = GetLastError();
        mediaIoError(lastError, "seek");
    }
    return result.QuadPart;
}
void MediaFile::write(const void* bytes, size_t size) {
    DWORD done = 0;
    if (size > MAXDWORD || !WriteFile(handle, bytes, DWORD(size), &done, nullptr) || done != size) {
        lastError = GetLastError();
        mediaIoError(lastError, "write");
    }
}
void MediaFile::read(void* bytes, size_t size) {
    DWORD done = 0;
    if (size > MAXDWORD || !ReadFile(handle, bytes, DWORD(size), &done, nullptr) || done != size) {
        lastError = GetLastError();
        mediaIoError(lastError, "read");
    }
}

namespace {
struct Header {
    uint32_t signature;
    int32_t width, height, frameRate;
    uint32_t crc;
};
constexpr uint32_t version = 0x31535443; // CTS1
uint32_t checksum(const void* data, size_t size) {
    return av_crc(av_crc_get_table(AV_CRC_32_IEEE_LE), 0, static_cast<const uint8_t*>(data), size);
}
void validate(bool ok) {
    if (!ok) throw std::runtime_error("invalid Studio recording cache");
}
}

CaptureJournal::CaptureJournal(const fs::path& dir, int width, int height, int frameRate)
    : meta(uniqueName(dir, L".meta"), MediaFile::Mode::Cache),
      video(sibling(meta.path, L".h264"), MediaFile::Mode::Cache),
      audio(sibling(meta.path, L".pcm"), MediaFile::Mode::Cache) {
    Header header{version, width, height, frameRate, 0};
    header.crc = checksum(&header, offsetof(Header, crc));
    meta.write(&header, sizeof header);
}
void CaptureJournal::logFrame(int frame, int64_t offset, int key, const uint8_t* bytes, int size) {
    CachePacket item{offset, size, frame, key, size ? checksum(bytes, size_t(size)) : 0, 0, 0};
    item.indexCrc = checksum(&item, offsetof(CachePacket, indexCrc));
    std::lock_guard guard(journalLock);
    meta.write(&item, sizeof item);
}
void CachePacket::verify(std::span<const uint8_t> data) const {
    validate(size_t(bytes) == data.size() && checksum(data.data(), data.size()) == payloadCrc);
}

namespace {
RecoveryInput readIndex(MediaFile& meta, MediaFile& video, MediaFile* audio) {
    const auto length = meta.seek(0, FILE_END);
    meta.seek(0);
    Header header{};
    validate(length >= int64_t(sizeof header));
    meta.read(&header, sizeof header);
    validate(header.signature == version && header.crc == checksum(&header, offsetof(Header, crc)));
    const auto dimension = [](int n) { return n >= 16 && n <= 16382 && n % 2 == 0; };
    validate(dimension(header.width) && dimension(header.height) && (header.frameRate == 30 || header.frameRate == 60));
    RecoveryInput input{video, audio, header.width, header.height, header.frameRate, 0, 0, {}};
    const int maxFrames = input.frameRate * 86400;
    const auto count = (length - int64_t(sizeof header)) / int64_t(sizeof(CachePacket));
    validate(count <= int64_t(maxFrames) * 2);
    const auto videoBytes = video.seek(0, FILE_END);
    int64_t offset = 0;
    int key = 0;
    for (int64_t i = 0; i < count; ++i) {
        CachePacket item{};
        meta.read(&item, sizeof item);
        if (item.indexCrc != checksum(&item, offsetof(CachePacket, indexCrc))) {
            if (i + 1 == count && !input.packets.empty()) break; // Torn final journal entry.
            validate(false);
        }
        validate(item.frame >= 0 && item.frame < maxFrames);
        if (item.bytes) {
            validate(item.offset == offset && item.bytes > 0 && item.bytes <= 256 * 1024 * 1024);
            validate(input.packets.empty() ? item.frame == 0 : input.packets.back().frame < item.frame);
            if (item.key == item.frame) key = item.frame;
            validate(item.key == key);
            offset += item.bytes;
            if (offset > videoBytes && i + 1 == count) break; // Incomplete final packet.
            validate(offset <= videoBytes);
            input.packets.push_back(item);
        }
        input.frames = std::max(input.frames, item.frame + 1);
    }
    if (input.packets.empty()) {
        validate(count == 0 && videoBytes == 0);
        return input;
    }
    if (audio) {
        input.samples = audio->seek(0, FILE_END) / 8;
        validate(input.samples <= int64_t(rate) * 86401);
        audio->seek(0);
    }
    return input;
}

fs::path destination(const fs::path& dir) {
    fs::create_directories(dir);
    SYSTEMTIME now{};
    GetLocalTime(&now);
    wchar_t name[64]{};
    swprintf_s(name, L"Recovered-%04u%02u%02u-%02u%02u%02u", now.wYear, now.wMonth, now.wDay,
               now.wHour, now.wMinute, now.wSecond);
    fs::path path = dir / (std::wstring(name) + L".mp4");
    for (int i = 1; fs::exists(path); ++i)
        path = dir / (std::wstring(name) + L"-" + std::to_wstring(i) + L".mp4");
    return path;
}

// Retain the original tracks for manual salvage, outside the scanner's scope.
// If the move fails, the durable strike counter still prevents another remux.
void quarantine(const fs::path& path) {
    const auto dir = path.parent_path() / L"quarantine";
    fs::create_directories(dir);
    if (GetFileAttributesW(dir.c_str()) & FILE_ATTRIBUTE_REPARSE_POINT) return;
    fs::rename(path, dir / path.filename());
    for (const auto* ext : {L".h264", L".pcm"}) {
        const auto track = sibling(path, ext);
        if (fs::exists(track)) fs::rename(track, dir / track.filename());
    }
    DeleteFileW(sibling(path, L".strike").c_str());
}

void recoverOne(const fs::path& path, const fs::path& recordingsDir) {
    // The owner creates the metadata first and releases it last. Keep this
    // exclusive claim until all track handles and the output are closed.
    MediaFile meta(path, MediaFile::Mode::Read);
    MediaFile strike(sibling(path, L".strike"), MediaFile::Mode::Strike);
    const auto previous = strike.seek(0, FILE_END);
    if (previous >= 2) {
        strike.discard();
        meta.discard();
        quarantine(path);
        return;
    }
    const auto videoPath = sibling(path, L".h264");
    const auto audioPath = sibling(path, L".pcm");
    const auto output = destination(recordingsDir);
    strike.write("!", 1);
    strike.flush(); // Persist before entering any parser, including native FFmpeg.
    try {
        MediaFile video(videoPath, MediaFile::Mode::Read);
        std::unique_ptr<MediaFile> audio;
        if (fs::exists(audioPath)) audio = std::make_unique<MediaFile>(audioPath, MediaFile::Mode::Read);
        const auto input = readIndex(meta, video, audio.get());
        if (!input.packets.empty()) remuxRecovery(input, output);
    } catch (...) {
        const auto reason = classifyException(std::current_exception());
        strike.discard();
        if (reason == StudioError::DestinationLocked || reason == StudioError::DestinationExists ||
            reason == StudioError::DiskFull || reason == StudioError::AccessDenied) {
            DeleteFileW(strike.path.c_str());
        } else if (previous == 1) {
            meta.discard();
            quarantine(path);
        }
        return;
    }
    DeleteFileW(videoPath.c_str());
    DeleteFileW(audioPath.c_str());
    strike.discard();
    DeleteFileW(strike.path.c_str());
    meta.discard();
    DeleteFileW(path.c_str());
}
}

void startRecovery(RecoveryWorker& worker, fs::path (*cacheDir)(), fs::path (*nextMovie)()) noexcept {
    if (worker.busy.exchange(true, std::memory_order_acq_rel)) return;
    if (worker.thread.joinable()) worker.thread.join();
    try {
        worker.thread = std::jthread([&worker, cacheDir, nextMovie] {
            struct Guard {
                std::atomic_bool& busy;
                HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
                ~Guard() {
                    if (SUCCEEDED(hr)) CoUninitialize();
                    busy.store(false, std::memory_order_release);
                }
            } guard{worker.busy};
            try { recoverOrphanRecordings(cacheDir(), nextMovie().parent_path()); }
            catch (...) { /* User folders may be unavailable. */ }
        });
    } catch (...) {
        worker.busy.store(false, std::memory_order_release);
    }
}

void recoverOrphanRecordings(const fs::path& cacheDir, const fs::path& recordingsDir) noexcept {
    if (cacheDir.empty() || recordingsDir.empty()) return;
    try {
        for (const auto& file : fs::directory_iterator(cacheDir)) {
            const auto& path = file.path();
            const auto stem = path.stem().wstring();
            if (path.extension() != L".meta" || !stem.starts_with(L"CoopStudio-{") || stem.size() != 49) continue;
            GUID id{};
            if (FAILED(IIDFromString(stem.c_str() + 11, &id))) continue;
            try { recoverOne(path, recordingsDir); }
            catch (...) { /* Active session or unavailable directory. Leave it intact. */ }
        }
    } catch (...) { /* Missing cache or directory removed during enumeration. */ }
}
}
