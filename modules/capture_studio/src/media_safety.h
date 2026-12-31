// Purpose: Padded BGRA surfaces and process-crash-safe Studio cache
// Entry: AlignedBgraPlane, CaptureJournal, recoverOrphanRecordings
// Layer: L4 capture_studio
// Ownership: Exclusive file handles, move-free buffers and per-session journal
// Thread: One plane per codec, serialized journal appends, independent recovery worker
// License: GPL-3.0
#pragma once
#include "media.h"
#include <malloc.h>
#include <thread>

namespace coop::capture_studio {
class AlignedBgraPlane {
    std::unique_ptr<uint8_t, decltype(&_aligned_free)> storage{nullptr, _aligned_free};
    int width = 0, height = 0, strideBytes = 0;
public:
    void resize(int w, int h);
    void copyFrom(const uint32_t* pixels);
    void copyTo(Pixels& pixels) const;
    uint8_t* data() const { return storage.get(); }
    int stride() const { return strideBytes; }
};

[[noreturn]] void mediaIoError(DWORD err, const char* what);
class MediaFile {
    HANDLE handle = INVALID_HANDLE_VALUE;
    bool removeOnClose = false;
public:
    enum class Mode { Cache, Read, Strike, Export };
    const fs::path path;
    DWORD lastError = 0;
    MediaFile(fs::path name, Mode mode);
    explicit MediaFile(const fs::path& dir, const wchar_t* ext = L".tmp");
    MediaFile(const MediaFile&) = delete;
    ~MediaFile();
    void discard() noexcept;
    void flush();
    void flushAndClose();
    void commit(const fs::path& output, bool allowOverwrite, std::stop_token stop);
    int64_t seek(int64_t pos, DWORD from = FILE_BEGIN);
    void write(const void* bytes, size_t size);
    void read(void* bytes, size_t size);
};

// A zero-length packet records a repeated frame even when the encoder still
// has jobs in flight. Only complete, checksummed entries are replayed.
struct CachePacket {
    int64_t offset;
    int32_t bytes, frame, key;
    uint32_t payloadCrc, reserved, indexCrc;
    void verify(std::span<const uint8_t> data) const;
};
class CaptureJournal {
    MediaFile meta;
    std::mutex journalLock;
public:
    MediaFile video, audio;
    CaptureJournal(const fs::path& dir, int width, int height, int frameRate);
    void logFrame(int frame, int64_t offset = 0, int key = 0, const uint8_t* bytes = nullptr, int size = 0);
};
struct RecoveryInput {
    MediaFile& video;
    MediaFile* audio;
    int width, height, frameRate;
    int frames = 0;
    int64_t samples = 0;
    std::vector<CachePacket> packets;
};
struct RecoveryWorker {
    std::atomic_bool busy{false};
    std::jthread thread;
};
void remuxRecovery(const RecoveryInput& input, const fs::path& output);
void startRecovery(RecoveryWorker& worker, fs::path (*cacheDir)(), fs::path (*nextMovie)()) noexcept;
void recoverOrphanRecordings(const fs::path& cacheDir, const fs::path& recordingsDir) noexcept;
}
