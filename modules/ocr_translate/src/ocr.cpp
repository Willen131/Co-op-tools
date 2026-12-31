// Purpose: PP-OCRv6 detection, direction and multilingual CTC using Windows ML
// Entry: recognize
// Layer: L4 ocr_translate
// Thread: Worker-Pool
// Ownership: request-scoped values and RAII resources
// License: GPL-3.0
// Adapted from DeepOcrEngine and its model/postprocessing routines, copyright (c) 2026 yuan278501381.
#include "table.h"
#include "model_init_gate.h"
#include <windows.h>
#include <roapi.h>
#include <bcrypt.h>
#include <dxgi1_3.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Storage.Streams.h>
#include <winrt/Windows.AI.MachineLearning.h>
#include <array>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <exception>
#include <fstream>
#include <memory>
#include <mutex>
#include <numeric>
#include <optional>
#include <sstream>
#include <thread>
#include <unordered_map>

namespace coop::ocr_translate {
namespace {
using namespace winrt;
using namespace winrt::Windows::AI::MachineLearning;
using namespace winrt::Windows::Storage::Streams;
struct ModelSpec {
    const char *name;
    const char *sha;
};
constexpr ModelSpec specs[] = {
#include "models.inc"
};
enum ModelId {
    Arabic,
    Classifier,
    Cyrillic,
    Korean,
    Detector,
    Medium,
    Small,
    Thai
};

ModelId recognizer(const Options &options) {
    const auto lang = options.language.substr(0, options.language.find('-'));
    if (lang == "ar" || lang == "fa" || lang == "ur")
        return Arabic;
    if (lang == "ru" || lang == "uk" || lang == "bg" || lang == "be" || lang == "sr")
        return Cyrillic;
    if (lang == "ko")
        return Korean;
    if (lang == "th")
        return Thai;
    return options.tier == "medium" ? Medium : Small;
}

std::vector<uint8_t> readModel(const fs::path &root, ModelId id) {
    const auto spec = specs[id];
    std::ifstream stream(root / spec.name, std::ios::binary | std::ios::ate);
    const auto length = stream.tellg();
    if (!stream || length < 8 || length > 90000000)
        throw std::runtime_error("model_missing");
    std::vector<uint8_t> bytes(static_cast<size_t>(length));
    if (!stream.seekg(0).read(reinterpret_cast<char *>(bytes.data()), length))
        throw std::runtime_error("model_read");
    uint8_t digest[32]{};
    if (BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, bytes.data(), static_cast<ULONG>(bytes.size()), digest,
                   32) < 0)
        throw std::runtime_error("model_hash");
    std::string hex;
    constexpr char alphabet[] = "0123456789ABCDEF";
    for (auto b : digest) {
        hex += alphabet[b >> 4];
        hex += alphabet[b & 15];
    }
    if (hex != spec.sha)
        throw std::runtime_error("model_digest_mismatch");
    // The seven pinned exports use IR10 with a single-byte version field.
    // System WinML accepts IR9. Never change the file or the IR7 classifier.
    if (id != Classifier && bytes[0] == 8 && bytes[1] == 10)
        bytes[1] = 9;
    return bytes;
}

std::vector<std::string> dictionary(const std::vector<uint8_t> &bytes) {
    std::string_view data(reinterpret_cast<const char *>(bytes.data()), bytes.size());
    constexpr std::string_view tag = "\x0a\x09"
                                     "character\x12";
    const auto offset = data.rfind(tag);
    if (offset == data.npos)
        throw std::runtime_error("model_dictionary");
    data.remove_prefix(offset + tag.size());
    size_t count = 0;
    for (int shift = 0;; shift += 7) {
        if (shift > 28 || data.empty())
            throw std::runtime_error("model_dictionary_length");
        const auto b = static_cast<uint8_t>(data.front());
        data.remove_prefix(1);
        count |= static_cast<size_t>(b & 127) << shift;
        if (b < 128)
            break;
    }
    if (count > data.size())
        throw std::runtime_error("model_dictionary_truncated");
    std::istringstream lines(std::string(data.substr(0, count)));
    std::vector<std::string> keys{""};
    for (std::string line; std::getline(lines, line);) {
        if (line.ends_with('\r'))
            line.pop_back();
        if (!line.empty())
            keys.push_back(line);
    }
    keys.emplace_back(" ");
    return keys;
}

struct PreparedModel {
    std::vector<uint8_t> bytes;
    std::vector<std::string> keys;
};

// Warm sessions can belong to a different device than the fresh request.
// Query the session itself and keep its DXGI interface alive through Close.
void closeSession(LearningModelSession &session, LearningModel &model) noexcept {
    com_ptr<IDXGIDevice3> dxgi;
    try {
        if (session) {
            if (auto d3d = session.Device().Direct3D11Device()) {
                using Access = ::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess;
                if (auto access = d3d.try_as<Access>())
                    access->GetInterface(__uuidof(IDXGIDevice3), dxgi.put_void());
            }
        }
    } catch (...) {}
    try { if (session) session.Close(); } catch (...) {}
    try { if (model) model.Close(); } catch (...) {}
    session = nullptr;
    model = nullptr;
    if (dxgi) dxgi->Trim();
}

struct WarmSession {
    WarmSession() = default;
    WarmSession(WarmSession &&) noexcept = default;
    ~WarmSession() { close(); }
    LearningModel model{nullptr};
    LearningModelSession session{nullptr};
    hstring input, output;
    std::vector<std::string> keys;
    void close() noexcept {
        closeSession(session, model);
        keys.clear();
    }
};

int slotId(ModelId id, bool gpu) noexcept {
    return static_cast<int>(id) * 2 + (gpu ? 1 : 0);
}

struct ModelCache {
    std::unordered_map<int, std::shared_ptr<const PreparedModel>> prepared;
    std::unordered_map<int, WarmSession> sessions;
};

struct PrewarmController {
    ModelInitGate init;
    std::mutex mutex;
    std::condition_variable_any cv;
    std::jthread worker;
    uint64_t generation{0};
    PrewarmState state{PrewarmState::Idle};
    std::string backend;
    fs::path modelsKey;
    ModelCache cache;
    std::vector<uint64_t> runningGens;

    ~PrewarmController() { release(); }

    static fs::path normalizeDir(const fs::path &dir) noexcept {
        std::error_code ec;
        auto canon = fs::weakly_canonical(dir, ec);
        return ec ? dir : canon;
    }

    void release() noexcept {
        std::jthread toJoin;
        ModelCache retired, late;
        uint64_t myGen = 0;
        {
            std::lock_guard lock(mutex);
            myGen = ++generation;
            if (worker.joinable()) {
                worker.request_stop();
                toJoin = std::move(worker);
            }
            std::swap(cache, retired);
            state = PrewarmState::Idle;
            backend.clear();
            modelsKey.clear();
            cv.notify_all();
        }
        if (toJoin.joinable())
            toJoin.join();
        std::unique_lock lock(mutex);
        // Wait for any superseded prewarm worker currently being joined elsewhere
        // before returning from release()/teardown to prevent UAF on ctrl.
        cv.wait(lock, [&] {
            return std::ranges::none_of(runningGens, [myGen](uint64_t g) { return g <= myGen; });
        });
        if (generation == myGen) {
            ++generation; // Also invalidate leases opened while the warmup worker was joining.
            std::swap(cache, late);
            state = PrewarmState::Idle;
            backend.clear();
            modelsKey.clear();
            cv.notify_all();
        }
    }

    std::optional<uint64_t> leaseGeneration(const fs::path &dir, std::stop_token stop) {
        auto key = normalizeDir(dir);
        std::unique_lock lock(mutex);
        if (key.empty()) return std::nullopt;
        if (modelsKey.empty()) modelsKey = key;
        if (modelsKey != key) return std::nullopt;
        const auto epoch = generation;
        // Demand waits off the UI thread, never owning the WinML construction lease.
        if (state == PrewarmState::Running)
            cv.wait(lock, stop, [&] { return generation != epoch || state != PrewarmState::Running; });
        check(stop);
        if (generation != epoch) return std::nullopt;
        return epoch;
    }

    std::optional<WarmSession> takeWarm(std::optional<uint64_t> epoch, int slot) {
        std::lock_guard lock(mutex);
        if (!epoch || *epoch != generation) return std::nullopt;
        auto it = cache.sessions.find(slot);
        if (it == cache.sessions.end() || !it->second.session)
            return std::nullopt;
        auto out = std::move(it->second);
        cache.sessions.erase(it);
        return out;
    }

    void giveBack(std::optional<uint64_t> epoch, int slot, WarmSession &&value) noexcept {
        try {
            std::lock_guard lock(mutex);
            // A trim or directory switch invalidates every outstanding lease.
            if (epoch && *epoch == generation && value.session && value.model && cache.sessions.size() < 8)
                cache.sessions.try_emplace(slot, std::move(value));
        } catch (...) {
            // The caller still owns an uncached session and closes it on scope exit.
        }
    }

    std::shared_ptr<const PreparedModel> findPrepared(std::optional<uint64_t> epoch, ModelId id) {
        std::lock_guard lock(mutex);
        if (!epoch || *epoch != generation) return {};
        const auto it = cache.prepared.find(static_cast<int>(id));
        return it == cache.prepared.end() ? nullptr : it->second;
    }
};

PrewarmController &prewarmController() {
    static PrewarmController controller;
    return controller;
}

class Network {
    const std::optional<uint64_t> epoch;
    const int slot;
    const int uncaughtAtEnter{std::uncaught_exceptions()};
    LearningModel model{nullptr};
    LearningModelSession session{nullptr};
    hstring input, output;

  public:
    std::vector<std::string> keys;
    Network(const Network &) = delete;
    Network(const Options &opts, ModelId id, LearningModelDevice &device, bool gpu,
            std::optional<uint64_t> generation) : epoch(generation), slot(slotId(id, gpu)) {
        auto &ctrl = prewarmController();
        auto init = ctrl.init.enter(opts.stop);
        if (!init) throw std::runtime_error("cancelled");
        if (auto warm = ctrl.takeWarm(epoch, slot)) {
            model = std::move(warm->model);
            session = std::move(warm->session);
            input = std::move(warm->input);
            output = std::move(warm->output);
            keys = std::move(warm->keys);
            return;
        }
        std::vector<uint8_t> ownedBytes;
        auto cached = ctrl.findPrepared(epoch, id);
        if (cached) keys = cached->keys;
        else {
            ownedBytes = readModel(opts.models, id);
            if (id != Detector && id != Classifier) keys = dictionary(ownedBytes);
        }
        const auto &bytes = cached ? cached->bytes : ownedBytes;
        check(opts.stop);
        if (!device)
            device = LearningModelDevice(gpu ? LearningModelDeviceKind::DirectXHighPerformance
                                             : LearningModelDeviceKind::Cpu);
        InMemoryRandomAccessStream stream;
        DataWriter writer(stream);
        writer.WriteBytes(bytes);
        if (writer.StoreAsync().get() != bytes.size())
            throw std::runtime_error("model_stream");
        writer.DetachStream();
        stream.Seek(0);
        try {
            model = LearningModel::LoadFromStream(RandomAccessStreamReference::CreateFromStream(stream));
            input = model.InputFeatures().GetAt(0).Name();
            output = model.OutputFeatures().GetAt(0).Name();
            session = LearningModelSession(model, device);
        } catch (...) {
            closeSession(session, model);
            throw;
        }
    }
    ~Network() {
        WarmSession value;
        value.model = std::move(model);
        value.session = std::move(session);
        value.input = std::move(input);
        value.output = std::move(output);
        value.keys = std::move(keys);
        if (std::uncaught_exceptions() == uncaughtAtEnter)
            prewarmController().giveBack(epoch, slot, std::move(value));
    }
    std::vector<float> run(const std::vector<float> &pixels, int w, int h) const {
        std::vector<int64_t> shape{1, 3, h, w};
        LearningModelBinding binding(session);
        // Parenthesize the WinML member to distinguish it from Winsock bind in the static gate.
        (binding.Bind)(input, TensorFloat::CreateFromArray(shape, pixels));
        auto eval = session.Evaluate(binding, L"ocr");
        if (!eval.Succeeded())
            throw std::runtime_error("winml_evaluate");
        auto tensor = eval.Outputs().Lookup(output).as<TensorFloat>();
        auto view = tensor.GetAsVectorView();
        std::vector<float> result(view.Size());
        if (result.empty() || view.GetMany(0, result) != result.size() ||
            !std::all_of(result.begin(), result.end(), [](float v) { return std::isfinite(v); }))
            throw std::runtime_error("winml_output");
        return result;
    }
};

// Bilinear sample into planar BGR. Classification and recognition pad on the right.
std::vector<float> blob(const Image &image, Rect r, int width, int height, int used, bool detection,
                        bool inverted = false) {
    constexpr float mean[] = {.485f, .456f, .406f}, dev[] = {.229f, .224f, .225f};
    const int area = width * height;
    std::vector<float> values(3 * area);
    const bool vertical = !detection && r.height > r.width * 1.5;
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < used; ++x) {
            double u = (x + .5) / used, v = (y + .5) / height;
            if (inverted) {
                u = 1 - u;
                v = 1 - v;
            }
            if (vertical) {
                std::swap(u, v);
                v = 1 - v;
            }
            const double sx = std::clamp(u * r.width - .5, 0., r.width - 1.);
            const double sy = std::clamp(v * r.height - .5, 0., r.height - 1.);
            const int x0 = static_cast<int>(sx), y0 = static_cast<int>(sy);
            const int x1 = std::min(x0 + 1, r.width - 1), y1 = std::min(y0 + 1, r.height - 1);
            for (int c = 0; c < 3; ++c) {
                auto sample = [&](int i, int j) { return image.pixel(r.x + i, r.y + j)[c]; };
                double a = std::lerp(sample(x0, y0), sample(x1, y0), sx - x0);
                double b = std::lerp(sample(x0, y1), sample(x1, y1), sx - x0);
                const float f = static_cast<float>(std::lerp(a, b, sy - y0) / 255.);
                values[c * area + y * width + x] = detection ? (f - mean[c]) / dev[c] : f * 2 - 1;
            }
        }
    return values;
}

// DB probability contours, score threshold and area/perimeter unclip in detector coordinates.
std::vector<Rect> detectTile(const Image &image, const Network &net, Rect tile) {
    double scale = std::min(2., 1280. / std::max(tile.width, tile.height));
    auto dim = [&](int d) { return std::max(32, static_cast<int>(std::round(d * scale / 32)) * 32); };
    const int w = dim(tile.width), h = dim(tile.height);
    auto map = net.run(blob(image, tile, w, h, w, true), w, h);
    if (map.size() != static_cast<size_t>(w * h))
        throw std::runtime_error("detector_shape");
    std::vector<Rect> boxes;
    std::vector<int> queue;
    for (int i = 0; i < w * h; ++i) {
        if (map[i] < .3f)
            continue;
        queue.assign(1, i);
        double sum = map[i];
        map[i] = -1;
        int l = i % w, t = i / w, r = l, b = t, perimeter = 0;
        for (size_t j = 0; j < queue.size(); ++j) {
            const int p = queue[j], x = p % w, y = p / w;
            l = std::min(x, l);
            r = std::max(x, r);
            t = std::min(y, t);
            b = std::max(y, b);
            for (int dy = -1; dy <= 1; ++dy)
                for (int dx = -1; dx <= 1; ++dx) {
                    int q = p + dy * w + dx;
                    if (x + dx < 0 || x + dx >= w || q < 0 || q >= w * h || (map[q] >= 0 && map[q] < .3f)) {
                        if (!dx || !dy)
                            ++perimeter;
                    } else if (map[q] >= .3f) {
                        sum += map[q];
                        map[q] = -1;
                        queue.push_back(q);
                    }
                }
        }
        if (r - l < 2 || b - t < 2 || sum / queue.size() < .55)
            continue;
        const double margin = 1.65 * queue.size() / std::max(1, perimeter);
        int x0 = std::max(0, static_cast<int>((l - margin) * tile.width / w));
        int y0 = std::max(0, static_cast<int>((t - margin) * tile.height / h));
        int x1 = std::min(tile.width, static_cast<int>(std::ceil((r + 1 + margin) * tile.width / w)));
        int y1 = std::min(tile.height, static_cast<int>(std::ceil((b + 1 + margin) * tile.height / h)));
        if (x1 <= x0 || y1 <= y0)
            continue;
        boxes.push_back({tile.x + x0, tile.y + y0, x1 - x0, y1 - y0});
        if (boxes.size() > 1024)
            throw std::runtime_error("too_many_regions");
    }
    return boxes;
}

bool duplicateBox(Rect a, Rect b) {
    const int w = std::min(a.x + a.width, b.x + b.width) - std::max(a.x, b.x);
    const int h = std::min(a.y + a.height, b.y + b.height) - std::max(a.y, b.y);
    if (w <= 0 || h <= 0) return false;
    const int64_t overlap = int64_t(w) * h;
    const int64_t first = int64_t(a.width) * a.height, second = int64_t(b.width) * b.height;
    return 2 * overlap >= first + second - overlap || 5 * overlap >= 4 * std::min(first, second);
}

std::vector<Rect> detect(const Image &image, const Network &net, std::stop_token stop) {
    if (image.height <= 1920 || image.height * 2 < image.width * 3)
        return detectTile(image, net, {0, 0, image.width, image.height});
    constexpr int height = 1280, stride = height - 192;
    const int travel = image.height - height;
    const int steps = (travel + stride - 1) / stride;
    struct Candidate {
        Rect box;
        int tile;
        bool clipped;
    };
    std::vector<Candidate> kept;
    for (int i = 0; i <= steps; ++i) {
        check(stop);
        const int top = travel * i / steps;
        auto boxes = detectTile(image, net, {0, top, image.width, height});
        check(stop);
        for (Rect box : boxes) {
            const bool clipped = (i && box.y <= top + 3) ||
                                 (i < steps && box.y + box.height >= top + height - 3);
            auto overlaps = [&](const Candidate &prior) {
                return prior.tile != i && prior.box.y + prior.box.height > top && duplicateBox(box, prior.box);
            };
            // Prefer intact detections to seam fragments, then the larger of two intact boxes.
            if (std::ranges::any_of(kept, [&](const Candidate &prior) {
                if (!overlaps(prior)) return false;
                if (clipped != prior.clipped) return clipped;
                return int64_t(prior.box.width) * prior.box.height >= int64_t(box.width) * box.height;
            })) continue;
            std::erase_if(kept, overlaps);
            kept.push_back({box, i, clipped});
            if (kept.size() > 4096) throw std::runtime_error("too_many_regions");
        }
    }
    std::vector<Rect> result;
    result.reserve(kept.size());
    for (const auto &item : kept) result.push_back(item.box);
    return result;
}

} // namespace
OcrResult decodeCtc(Rect box, const std::vector<float> &scores, const std::vector<std::string> &keys, int used,
                    int width, bool arabic) {
    using namespace winrt;
    if (keys.empty() || scores.size() % keys.size() != 0 || scores.size() / keys.size() != static_cast<size_t>(width / 8))
        throw std::runtime_error("ctc_shape");
    const int steps = std::min(width / 8, (used + 7) / 8 + 1);
    OcrResult block{"", box, {}, 0};
    size_t last = 0, tokens = 0;
    std::vector<size_t> boundaries;
    for (int i = 0; i < steps; ++i) {
        const auto row = scores.data() + i * keys.size();
        const auto top = std::max_element(row, row + keys.size());
        size_t index = static_cast<size_t>(top - row);
        if (index != 0 && index != last) {
            const auto units=to_hstring(keys[index]).size();
            if (arabic) boundaries.push_back(block.charBoxes.size());
            ++tokens;
            block.text += keys[index];
            block.confidence += *top;
            int x = box.x + box.width * i / steps;
            block.charBoxes.insert(block.charBoxes.end(),units,Rect{x,box.y,std::max(1,box.width/steps),box.height});
        }
        last = index;
    }
    if (tokens) block.confidence /= static_cast<float>(tokens);
    if (!arabic) return block;
    std::wstring text(to_hstring(block.text));
    if (!std::any_of(text.begin(), text.end(), [](wchar_t c) {
            return (c >= 0x600 && c <= 0x6ff) || (c >= 0x750 && c <= 0x77f) || (c >= 0x8a0 && c <= 0x8ff) ||
                   (c >= 0xfb50 && c <= 0xfdff) || (c >= 0xfe70 && c <= 0xfeff);
        }))
        return block;
    auto flip = [&](size_t first, size_t last) {
        std::reverse(text.begin() + first, text.begin() + last);
        std::reverse(block.charBoxes.begin() + first, block.charBoxes.begin() + last);
    };
    // Reverse token order without reversing ligatures or surrogate pairs.
    boundaries.push_back(text.size());
    for (size_t n=1;n<boundaries.size();++n) {
        const auto start=boundaries[n-1];
        if (boundaries[n]>start+1 && !(text[start]<128 && iswalnum(text[start]))) flip(start,boundaries[n]);
    }
    flip(0, text.size());
    auto latin = [](wchar_t c) {
        return (c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || c == L'_' ||
               c == L'-' || (c >= 0x660 && c <= 0x669);
    };
    for (size_t i = 0; i < text.size();) {
        if (!latin(text[i])) {
            ++i;
            continue;
        }
        size_t start = i++;
        while (i < text.size() &&
               (latin(text[i]) || (i + 1 < text.size() && wcschr(L".,:/%", text[i]) && latin(text[i + 1]))))
            ++i;
        flip(start, i);
    }
    block.text = to_string(text);
    return block;
}

namespace {
Page deep(const Image &image, const Options &opts, bool gpu, std::optional<uint64_t> epoch) {
    LearningModelDevice device{nullptr}; // A warm session already owns its actual device.
    Page page{{}, gpu ? "directml" : "cpu", {}};
    auto boxes = detect(image, Network(opts, Detector, device, gpu, epoch), opts.stop);
    check(opts.stop);
    if (boxes.empty())
        return page;
    std::vector<bool> rotations;
    auto scaled = [](Rect r) {
        return static_cast<int>(std::ceil(
            48. * (r.height > 1.5 * r.width ? double(r.height) / r.width : double(r.width) / r.height)));
    };
    if (fs::exists(opts.models / specs[Classifier].name)) {
        Network cls(opts, Classifier, device, gpu, epoch);
        for (auto r : boxes) {
            check(opts.stop);
            auto angle = cls.run(blob(image, r, 192, 48, std::min(192, scaled(r)), false), 192, 48);
            if (angle.size() != 2)
                throw std::runtime_error("angle_shape");
            rotations.push_back(angle[1] > .9f);
        }
    }
    auto id = recognizer(opts);
    Network rec(opts, id, device, gpu, epoch);
    for (size_t i = 0; i < boxes.size(); ++i) {
        check(opts.stop);
        auto r = boxes[i];
        int used = std::min(1536, scaled(r)), width = std::max(320, ((used + 63) / 64) * 64);
        auto pixels = blob(image, r, width, 48, used, false, !rotations.empty() && rotations[i]);
        auto block = decodeCtc(r, rec.run(pixels, width, 48), rec.keys, used, width, id==Arabic);
        // The Chinese angle model can be very confident on upside-down Thai and Korean.
        // Compare both CTC scores before accepting a proposed flip.
        if (!rotations.empty() && rotations[i]) {
            auto alt =
                decodeCtc(r, rec.run(blob(image, r, width, 48, used, false), width, 48), rec.keys, used, width, id==Arabic);
            if (alt.confidence >= block.confidence)
                block = std::move(alt);
        }
        if (!block.text.empty() && block.confidence >= .45f)
            page.blocks.push_back(std::move(block));
    }
    orderBlocks(page.blocks, id == Arabic);
    return page;
}
} // namespace

Page recognize(const Image &image, const Options &opts) {
    check(opts.stop);
    if (opts.engine == "windows")
        return nativeOcr(image, opts);
    const auto epoch = prewarmController().leaseGeneration(opts.models, opts.stop);
    if (opts.engine == "cpu" || opts.engine == "directml")
        return deep(image, opts, opts.engine == "directml", epoch);
    if (opts.engine != "auto")
        throw std::invalid_argument("engine");
    std::string failures;
    for (bool gpu : {true, false}) {
        check(opts.stop);
        try {
            auto page = deep(image, opts, gpu, epoch);
            page.fallback = failures;
            return page; // An empty page is a valid inference result.
        } catch (const winrt::hresult_error &e) {
            failures += "winml_" + std::to_string(e.code().value) + " ";
        } catch (const std::exception &e) {
            failures += std::string(e.what()) + " ";
        }
    }
    check(opts.stop);
    auto page = nativeOcr(image, opts);
    page.fallback = failures;
    return page;
}

fs::path resolveModelsDir(const fs::path &exeDir, const fs::path &sharedData) {
    auto hasDetector = [](const fs::path &dir) noexcept {
        std::error_code ec;
        return !dir.empty() && fs::is_regular_file(dir / specs[Detector].name, ec);
    };
    const fs::path parent = exeDir.parent_path();
    std::wstring roaming(32768, L'\0');
    DWORD n = GetEnvironmentVariableW(L"APPDATA", roaming.data(), static_cast<DWORD>(roaming.size()));
    fs::path external;
    if (n && n < roaming.size()) {
        roaming.resize(n);
        if (fs::path(roaming).is_absolute())
            external = fs::path(roaming) / L"CoopTools" / L"models" / L"ocr";
    }
    const std::array<fs::path, 9> candidates{
        exeDir / L"models",
        exeDir / L"ocr-models",
        sharedData / L"ocr" / L"models",
        sharedData / L"models" / L"ocr",
        external,
        exeDir / L".build" / L"ocr-models",
        parent / L"models",
        parent / L"ocr-models",
        parent / L".build" / L"ocr-models",
    };
    for (const auto &cand : candidates) {
        if (hasDetector(cand))
            return cand;
    }
    return exeDir / L"models";
}

void startPrewarm(const fs::path &modelsDir, bool preferGpu) noexcept {
    PrewarmController *active = nullptr;
    uint64_t myGen = 0;
    try {
        auto &ctrl = prewarmController();
        active = &ctrl;
        const auto key = PrewarmController::normalizeDir(modelsDir);
        std::jthread oldWorker;
        ModelCache retired;
        {
            std::lock_guard lock(ctrl.mutex);
            if (ctrl.modelsKey == key &&
                (ctrl.state == PrewarmState::Running || ctrl.state == PrewarmState::Ready ||
                 ctrl.state == PrewarmState::FallbackWindows)) {
                return;
            }
            myGen = ++ctrl.generation;
            if (ctrl.worker.joinable()) {
                ctrl.worker.request_stop();
                oldWorker = std::move(ctrl.worker);
            }
            std::swap(ctrl.cache, retired);
            ctrl.modelsKey = key;
            ctrl.backend.clear();
            ctrl.state = PrewarmState::Running;
            ctrl.cv.notify_all(); // Wake superseded generations before joining their worker.
        }
        if (oldWorker.joinable())
            oldWorker.join();

        std::lock_guard lock(ctrl.mutex);
        if (ctrl.generation != myGen || ctrl.worker.joinable())
            return;
        ctrl.runningGens.push_back(myGen);
        try {
            ctrl.worker = std::jthread([&ctrl, modelsDir, key, preferGpu, myGen](std::stop_token stop) {
                (void)SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
                struct WorkerExit {
                    PrewarmController &owner;
                    uint64_t gen;
                    ~WorkerExit() {
                        std::lock_guard g(owner.mutex);
                        auto it = std::find(owner.runningGens.begin(), owner.runningGens.end(), gen);
                        if (it != owner.runningGens.end()) owner.runningGens.erase(it);
                        owner.cv.notify_all();
                    }
                } workerExit{ctrl, myGen};
                struct PrewarmApt {
                HRESULT hr = RoInitialize(RO_INIT_MULTITHREADED);
                ~PrewarmApt() {
                    if (SUCCEEDED(hr)) {
                        RoUninitialize();
                    }
                }
            } apt;
            auto finish = [&](PrewarmState st, std::string be) {
                std::lock_guard g(ctrl.mutex);
                if (ctrl.generation == myGen && ctrl.modelsKey == key) {
                    ctrl.state = st;
                    ctrl.backend = std::move(be);
                    ctrl.cv.notify_all();
                }
            };
            if (stop.stop_requested()) {
                finish(PrewarmState::Idle, {});
                return;
            }
            std::error_code ec;
            if (!fs::is_regular_file(modelsDir / specs[Detector].name, ec) ||
                !fs::is_regular_file(modelsDir / specs[Small].name, ec)) {
                finish(PrewarmState::FallbackWindows, "windows");
                return;
            }
            try {
                if (FAILED(apt.hr) && apt.hr != RPC_E_CHANGED_MODE) check_hresult(apt.hr);
                auto init = ctrl.init.enter(stop);
                if (!init) { finish(PrewarmState::Idle, {}); return; }
                auto loadSlot = [&](const LearningModelDevice &dev, const PreparedModel &prep) -> WarmSession {
                    check(stop);
                    InMemoryRandomAccessStream stream;
                    DataWriter writer(stream);
                    writer.WriteBytes(prep.bytes);
                    if (writer.StoreAsync().get() != prep.bytes.size())
                        throw std::runtime_error("model_stream");
                    writer.DetachStream();
                    stream.Seek(0);
                    WarmSession ws;
                    ws.model = LearningModel::LoadFromStream(RandomAccessStreamReference::CreateFromStream(stream));
                    ws.input = ws.model.InputFeatures().GetAt(0).Name();
                    ws.output = ws.model.OutputFeatures().GetAt(0).Name();
                    ws.session = LearningModelSession(ws.model, dev);
                    ws.keys = prep.keys;
                    return ws;
                };
                PreparedModel det{readModel(modelsDir, Detector), {}};
                check(stop);
                PreparedModel rec{readModel(modelsDir, Small), {}};
                rec.keys = dictionary(rec.bytes);
                check(stop);
                std::optional<PreparedModel> cls;
                if (fs::is_regular_file(modelsDir / specs[Classifier].name, ec))
                    cls = PreparedModel{readModel(modelsDir, Classifier), {}};

                bool warmed = false;
                std::string usedBackend;
                std::unordered_map<int, WarmSession> sessions;
                const std::array<bool, 2> order = preferGpu ? std::array<bool, 2>{true, false}
                                                            : std::array<bool, 2>{false, false};
                for (size_t i = 0; i < (preferGpu ? 2u : 1u); ++i) {
                    const bool gpu = order[i];
                    check(stop);
                    try {
                        LearningModelDevice dev(gpu ? LearningModelDeviceKind::DirectXHighPerformance
                                                    : LearningModelDeviceKind::Cpu);
                        sessions.clear();
                        sessions.emplace(slotId(Detector, gpu), loadSlot(dev, det));
                        sessions.emplace(slotId(Small, gpu), loadSlot(dev, rec));
                        usedBackend = gpu ? "directml" : "cpu";
                        warmed = true;
                        break;
                    } catch (...) {
                        sessions.clear();
                        if (stop.stop_requested())
                            break;
                    }
                }
                if (stop.stop_requested()) {
                    finish(PrewarmState::Idle, {});
                    return;
                }
                if (warmed) {
                    ModelCache built;
                    built.prepared.emplace(int(Detector), std::make_shared<PreparedModel>(std::move(det)));
                    built.prepared.emplace(int(Small), std::make_shared<PreparedModel>(std::move(rec)));
                    if (cls)
                        built.prepared.emplace(int(Classifier), std::make_shared<PreparedModel>(std::move(*cls)));
                    built.sessions = std::move(sessions);
                    std::lock_guard g(ctrl.mutex);
                    if (ctrl.generation == myGen && ctrl.modelsKey == key) {
                        std::swap(ctrl.cache, built);
                        ctrl.state = PrewarmState::Ready;
                        ctrl.backend = std::move(usedBackend);
                        ctrl.cv.notify_all();
                        return;
                    }
                } else {
                    finish(PrewarmState::FallbackWindows, "windows");
                }
            } catch (...) {
                if (stop.stop_requested())
                    finish(PrewarmState::Idle, {});
                else
                    finish(PrewarmState::FallbackWindows, "windows");
            }
        });
        } catch (...) {
            auto it = std::find(ctrl.runningGens.begin(), ctrl.runningGens.end(), myGen);
            if (it != ctrl.runningGens.end()) ctrl.runningGens.erase(it);
            throw;
        }
    } catch (...) {
        // A failed thread launch or directory update must not strand a waiting request.
        if (active && myGen) {
            std::lock_guard lock(active->mutex);
            if (active->generation == myGen) {
                active->state = PrewarmState::Idle;
                active->backend.clear();
                active->cv.notify_all();
            }
        }
    }
}

PrewarmSnapshot prewarmSnapshot() noexcept {
    auto &ctrl = prewarmController();
    std::lock_guard lock(ctrl.mutex);
    return {ctrl.state, ctrl.backend, ctrl.modelsKey};
}

PrewarmSnapshot waitPrewarm(uint32_t timeoutMs) noexcept {
    auto &ctrl = prewarmController();
    std::unique_lock lock(ctrl.mutex);
    ctrl.cv.wait_for(lock, std::chrono::milliseconds(timeoutMs),
                     [&] { return ctrl.state != PrewarmState::Running; });
    return {ctrl.state, ctrl.backend, ctrl.modelsKey};
}

void releasePrewarm() noexcept {
    prewarmController().release();
}
} // namespace coop::ocr_translate
