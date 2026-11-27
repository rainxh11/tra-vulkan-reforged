#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <list>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

#include "opus_multistream.h"
#include "tra_geometry.hpp"
#include "zstd.h"

namespace {
constexpr uint32_t mib = 1024 * 1024;
constexpr uint32_t volume_bytes = 0x9600000;
constexpr unsigned max_volumes = 256;
constexpr uint32_t max_virtual_file_bytes = 0x40000000;
constexpr size_t block_cache_bytes = 40 * mib;

// Verified vertex ranges in the release archive's native Lara models. Check
// the entire vertex payload before marking it so other archive layouts safely
// retain their original data.
void tag_lara_vertices(size_t block, uint8_t* data, size_t bytes)
{
    struct Mesh {
        size_t block, offset, vertices;
        uint64_t hash;
    };
    constexpr Mesh meshes[]{
        {28500, 618896, 14783, 0x93a22ec20c92d718}, // Title model
        {28970, 771960, 13924, 0xc06ba650e9c61fb4}, // Gameplay model
        {29250, 14696, 12288, 0xb40eb903c493b4d1},  // g_lara
    };
    if (bytes != mib)
        return;
    for (const auto& mesh : meshes) {
        if (block != mesh.block)
            continue;
        auto* start = data + mesh.offset;
        const size_t length = mesh.vertices * 16;
        uint64_t hash = 14695981039346656037ull;
        for (size_t i = 0; i < length; ++i)
            hash = (hash ^ start[i]) * 1099511628211ull;
        if (hash != mesh.hash)
            return;
        // The native vertices use the top 16 bits of IEEE float for UVs.
        // Shift the exponent by 16 to tag them until the renderer restores UV.
        for (size_t i = 0; i < length; i += 16) {
            for (size_t field : {size_t(12), size_t(14)}) {
                auto* word = start + i + field;
                uint16_t uv = uint16_t(word[0] | (word[1] << 8));
                uv = uv & 0x7fff ? static_cast<uint16_t>(uv + 0x800) : uint16_t(0x4980);
                word[0] = static_cast<uint8_t>(uv);
                word[1] = static_cast<uint8_t>(uv >> 8);
            }
        }
        return;
    }
}

#pragma pack(push, 1)
struct Header {
    char magic[8];
    uint32_t block_size, volumes, clips, spans;
    uint64_t sizes_at, blocks_at, clips_at, spans_at;
};
struct Block { uint64_t offset; uint32_t size; };
struct Clip { uint64_t offset; uint32_t size, rate, channels, frames; };
struct Span { uint64_t position; uint32_t size, clip, sample; };
#pragma pack(pop)
static_assert(sizeof(Header) == 56 && sizeof(Block) == 12 && sizeof(Clip) == 24 && sizeof(Span) == 20);

using Bytes = std::vector<uint8_t>;
using PCM = std::vector<int16_t>;

void require(bool condition)
{
    if (!condition)
        throw std::runtime_error("Invalid TRA release archive");
}

PCM decode_opus(const Bytes& input, const Clip& clip)
{
    OpusMSDecoder* decoder = nullptr;
    struct Cleanup {
        OpusMSDecoder*& ptr;
        ~Cleanup() { if (ptr) opus_multistream_decoder_destroy(ptr); }
    } cleanup{decoder};
    unsigned preskip = 0;
    unsigned packet_number = 0;
    PCM pcm;
    auto expected = static_cast<size_t>((uint64_t(clip.frames) * 48000 + clip.rate - 1) / clip.rate);
    pcm.reserve((expected + 5760) * clip.channels);
    PCM scratch(5760 * clip.channels);
    Bytes packet;
    for (size_t page = 0; page < input.size();) {
        require(input.size() - page >= 27 && !std::memcmp(input.data() + page, "OggS\0", 5));
        size_t count = input[page + 26];
        size_t body = page + 27 + count;
        require(body <= input.size());
        for (size_t seg = page + 27; seg < page + 27 + count; ++seg) {
            const size_t bytes = input[seg];
            require(bytes <= input.size() - body && packet.size() + bytes <= 65536);
            packet.insert(packet.end(), input.begin() + body, input.begin() + body + bytes);
            body += bytes;
            if (bytes == 255)
                continue;
            if (packet_number == 0) {
                require(packet.size() >= 19 && !std::memcmp(packet.data(), "OpusHead", 8) &&
                        packet[9] == clip.channels);
                preskip = packet[10] | (packet[11] << 8);
                std::array<unsigned char, 8> mapping{0, 1};
                int streams = 1, coupled = clip.channels == 2;
                if (packet[18]) {
                    require(packet.size() >= 21 + clip.channels);
                    streams = packet[19];
                    coupled = packet[20];
                    std::copy_n(packet.data() + 21, clip.channels, mapping.data());
                } else {
                    require(clip.channels <= 2);
                }
                int error = OPUS_OK;
                decoder = opus_multistream_decoder_create(48000, clip.channels, streams, coupled,
                                                           mapping.data(), &error);
                require(error == OPUS_OK && decoder != nullptr);
            } else if (packet_number > 1) {
                require(!packet.empty() && decoder != nullptr);
                int samples = opus_multistream_decode(decoder, packet.data(),
                    static_cast<opus_int32>(packet.size()), scratch.data(), 5760, 0);
                require(samples > 0);
                auto skip = std::min(preskip, static_cast<unsigned>(samples));
                preskip -= skip;
                pcm.insert(pcm.end(), scratch.begin() + skip * clip.channels,
                           scratch.begin() + samples * clip.channels);
                require(pcm.size() <= (expected + 5760) * clip.channels);
            }
            ++packet_number;
            packet.clear();
        }
        page = body;
    }
    require(packet.empty() && pcm.size() >= expected * clip.channels);
    if (clip.rate == 48000) {
        pcm.resize(static_cast<size_t>(clip.frames) * clip.channels);
        return pcm;
    }
    // The engine's stream clocks and loop points are in the original sample rate.
    for (uint32_t frame = 0; frame < clip.frames; ++frame) {
        uint64_t position = uint64_t(frame) * 48000;
        size_t left = static_cast<size_t>(position / clip.rate) * clip.channels;
        size_t right = std::min(left + clip.channels, (expected - 1) * clip.channels);
        int fraction = position % clip.rate;
        for (unsigned channel = 0; channel < clip.channels; ++channel) {
            int result_sample = (pcm[left + channel] * static_cast<int>(clip.rate - fraction)
                + pcm[right + channel] * fraction) / static_cast<int>(clip.rate);
            pcm[size_t(frame) * clip.channels + channel] = static_cast<int16_t>(result_sample);
        }
    }
    pcm.resize(static_cast<size_t>(clip.frames) * clip.channels);
    return pcm;
}

std::array<uint8_t, 36> engine_frame(const PCM& pcm, const Clip& clip, uint64_t first, unsigned channel)
{
    static constexpr int16_t steps[] = {
        7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31,
        34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143,
        157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544,
        598, 658, 724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707,
        1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871,
        5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635,
        13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767
    };
    static constexpr int changes[]{-1, -1, -1, -1, 2, 4, 6, 8};
    auto sample = [&](uint64_t position) {
        return position < clip.frames ? int(pcm[size_t(position) * clip.channels + channel]) : 0;
    };
    int history = sample(first);
    int peak = 0;
    for (unsigned i = 1; i < 8; ++i)
        peak = std::max(peak, std::abs(sample(first + i) - sample(first + i - 1)));
    int index = 0;
    while (index < 88 && steps[index] * 3 < peak)
        ++index;
    std::array<uint8_t, 36> result{};
    result[0] = static_cast<uint8_t>(history);
    result[1] = static_cast<uint8_t>(uint16_t(history) >> 8);
    result[2] = static_cast<uint8_t>(index);
    for (unsigned i = 1; i < 64; ++i) {
        const int difference = sample(first + i) - history;
        const int step = std::min(4 * steps[index], 32764);
        const int code = std::min(7, std::abs(difference) * 8 / step);
        const int magnitude = step * (2 * code + 1);
        history = std::clamp(history + (difference < 0 ? -((magnitude + 31) / 32) : magnitude / 32),
                             -32768, 32767);
        index = std::clamp(index + changes[code], 0, 88);
        result[4 + i / 2] |= static_cast<uint8_t>((code | (difference < 0 ? 8 : 0)) << (4 * (i & 1)));
    }
    return result;
}

class Archive {
public:
    Archive() {
        wchar_t exe[MAX_PATH];
        DWORD length = GetModuleFileNameW(nullptr, exe, MAX_PATH);
        require(length && length < MAX_PATH);
        auto directory = std::filesystem::path(exe).parent_path();
        lara_mesh_8x = tra::geometry::read_settings(directory / L"user_data" / L"geometry.toml").lara_mesh_8x;
        file.open(directory / L"bigfile.trazst", std::ios::binary | std::ios::ate);
        require(bool(file));
        file_size = static_cast<uint64_t>(file.tellg());
        Header header{};
        read(0, &header, sizeof header);
        require(!std::memcmp(header.magic, "TRAZREL1", 8) &&
                header.block_size >= 256 * 1024 && header.block_size <= 2 * mib &&
                !(header.block_size & (header.block_size - 1)) && !(volume_bytes % header.block_size) &&
                header.volumes > 0 && header.volumes <= max_volumes && header.clips > 0 && header.clips < 100000 &&
                header.spans > 0 && header.spans < 2000000);
        block_bytes = header.block_size;
        compressed_block.reset(new uint8_t[ZSTD_COMPRESSBOUND(block_bytes)]);
        table(sizes, header.sizes_at, header.volumes);
        table(blocks, header.blocks_at, header.volumes * (volume_bytes / block_bytes));
        table(clips, header.clips_at, header.clips);
        table(spans, header.spans_at, header.spans);
        for (size_t index = 0; index < sizes.size(); ++index)
            require(sizes[index] && sizes[index] <= max_virtual_file_bytes &&
                    sizes[index] <= uint64_t(volume_bytes) * (sizes.size() - index));
        uint64_t edge = 0;
        for (const auto& clip : clips)
            require(clip.size && clip.size <= 64 * mib && clip.rate >= 7000 && clip.rate <= 48000
                && clip.channels >= 1 && clip.channels <= 8 && clip.frames && clip.frames <= 20000000
                && uint64_t(clip.frames) * clip.channels <= 80000000);
        for (const auto& span : spans) {
            require(span.position >= edge && span.position < uint64_t(volume_bytes) * sizes.size() &&
                span.clip < clips.size() && span.size && span.size <= volume_bytes &&
                !(span.size % (36 * clips[span.clip].channels)));
            edge = span.position + span.size;
        }
    }

    uint32_t size(unsigned volume) const { return sizes.at(volume); }

    void copy(uint64_t position, uint8_t* output, size_t count)
    {
        uint64_t end = position + count;
        for (auto current = position; current < end;) {
            size_t index = static_cast<size_t>(current / block_bytes);
            size_t offset = static_cast<size_t>(current % block_bytes);
            size_t length = static_cast<size_t>(std::min<uint64_t>(end - current, block_bytes - offset));
            const auto* data = get_block(index);
            std::memcpy(output + size_t(current - position), data + offset, length);
            current += length;
        }
        auto overlay = std::lower_bound(spans.begin(), spans.end(), position,
            [](const Span& span, uint64_t start) { return span.position + span.size <= start; });
        for (; overlay != spans.end() && overlay->position < end; ++overlay) {
            const Clip& clip = clips[overlay->clip];
            const PCM& pcm = get_clip(overlay->clip);
            const uint64_t start = std::max(position, overlay->position);
            const uint64_t finish = std::min(end, overlay->position + overlay->size);
            const size_t group_frames = overlay->size / (36 * clip.channels);
            for (auto current = start; current < finish;) {
                size_t offset = size_t(current - overlay->position);
                size_t frame = offset / 36;
                auto bytes = engine_frame(pcm, clip, uint64_t(overlay->sample) + (frame % group_frames) * 64,
                                          static_cast<unsigned>(frame / group_frames));
                size_t amount = static_cast<size_t>(std::min<uint64_t>(36 - offset % 36, finish - current));
                std::memcpy(output + size_t(current - position), bytes.data() + offset % 36, amount);
                current += amount;
            }
        }
    }

private:
    void read(uint64_t offset, void* output, size_t count)
    {
        require(offset <= file_size && count <= file_size - offset);
        file.clear();
        file.seekg(static_cast<std::streamoff>(offset));
        file.read(static_cast<char*>(output), static_cast<std::streamsize>(count));
        require(bool(file));
    }

    template <class T> void table(std::vector<T>& output, uint64_t offset, size_t count)
    {
        output.resize(count);
        read(offset, output.data(), count * sizeof(T));
    }

    const uint8_t* get_block(size_t index)
    {
        if (const auto hit = block_lookup.find(index); hit != block_lookup.end()) {
            block_cache.splice(block_cache.begin(), block_cache, hit->second);
            return hit->second->second.get();
        }

        const Block& block = blocks.at(index);
        require(block.size && block.size <= ZSTD_COMPRESSBOUND(block_bytes));
        std::unique_ptr<uint8_t[]> data;
        if (block_cache.size() == block_cache_bytes / block_bytes) {
            block_lookup.erase(block_cache.back().first);
            data = std::move(block_cache.back().second);
            block_cache.pop_back();
        } else {
            data.reset(new uint8_t[block_bytes]);
        }
        read(block.offset, compressed_block.get(), block.size);
        require(ZSTD_decompress(data.get(), block_bytes, compressed_block.get(), block.size) == block_bytes);
        if (lara_mesh_8x)
            tag_lara_vertices(index, data.get(), block_bytes);
        const auto entry = block_cache.emplace(block_cache.begin(), index, std::move(data));
        try {
            block_lookup.emplace(index, entry);
        } catch (...) {
            block_cache.erase(entry);
            throw;
        }
        return entry->second.get();
    }

    const PCM& get_clip(uint32_t index)
    {
        auto found = std::find_if(clip_cache.begin(), clip_cache.end(),
            [index](const auto& cached) { return cached.first == index; });
        if (found != clip_cache.end()) {
            clip_cache.splice(clip_cache.begin(), clip_cache, found);
        } else {
            const Clip& clip = clips[index];
            size_t target = size_t(clip.frames) * clip.channels * sizeof(int16_t);
            while (!clip_cache.empty() && target + clip_cache_bytes > 96 * mib) {
                clip_cache_bytes -= clip_cache.back().second.size() * sizeof(int16_t);
                clip_cache.pop_back();
            }
            Bytes input(clip.size);
            read(clip.offset, input.data(), input.size());
            auto pcm = decode_opus(input, clip);
            clip_cache.emplace_front(index, std::move(pcm));
            clip_cache_bytes += target;
        }
        return clip_cache.front().second;
    }

    std::ifstream file;
    uint64_t file_size = 0;
    std::vector<uint32_t> sizes;
    std::vector<Block> blocks;
    std::vector<Clip> clips;
    std::vector<Span> spans;
    using BlockCache = std::list<std::pair<size_t, std::unique_ptr<uint8_t[]>>>;
    BlockCache block_cache;
    std::unordered_map<size_t, BlockCache::iterator> block_lookup;
    uint32_t block_bytes = 0;
    bool lara_mesh_8x = false;
    std::unique_ptr<uint8_t[]> compressed_block;
    std::list<std::pair<uint32_t, PCM>> clip_cache;
    size_t clip_cache_bytes = 0;
};

struct OpenFile { unsigned volume; uint64_t position; };
std::mutex mutex;
std::unordered_map<HANDLE, OpenFile> handles;

Archive& archive() { static Archive store; return store; }

template<class Char> int volume_number(const Char* path)
{
    if (!path)
        return -1;
    auto begin = path;
    for (; *path; ++path)
        if (*path == '\\' || *path == '/')
            begin = path + 1;
    if (path - begin != 11)
        return -1;
    constexpr char name[] = "bigfile.";
    for (unsigned i = 0; i < 8; ++i) {
        auto value = begin[i];
        if (value >= 'A' && value <= 'Z')
            value = static_cast<Char>(value + ('a' - 'A'));
        if (value != name[i])
            return -1;
    }
    int result = 0;
    for (unsigned i = 8; i < 11; ++i) {
        if (begin[i] < '0' || begin[i] > '9')
            return -1;
        result = result * 10 + (begin[i] - '0');
    }
    return result < static_cast<int>(max_volumes) ? result : -1;
}

HANDLE open_volume(int volume, DWORD access, DWORD creation)
{
    if ((access & GENERIC_WRITE) || creation != OPEN_EXISTING) {
        SetLastError(ERROR_ACCESS_DENIED);
        return INVALID_HANDLE_VALUE;
    }
    try {
        std::lock_guard<std::mutex> lock(mutex);
        archive().size(volume);
        HANDLE handle = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!handle)
            return INVALID_HANDLE_VALUE;
        try {
            handles.emplace(handle, OpenFile{static_cast<unsigned>(volume), 0});
        } catch (...) {
            CloseHandle(handle);
            throw;
        }
        return handle;
    } catch (...) {
        SetLastError(ERROR_INVALID_DATA);
        return INVALID_HANDLE_VALUE;
    }
}
}

#define TRA_API extern "C" __declspec(dllexport)

TRA_API HANDLE WINAPI TraCreateFileA(LPCSTR path, DWORD access, DWORD share,
    LPSECURITY_ATTRIBUTES security, DWORD creation, DWORD flags, HANDLE model)
{
    int volume = volume_number(path);
    return volume >= 0 ? open_volume(volume, access, creation)
        : CreateFileA(path, access, share, security, creation, flags, model);
}

TRA_API HANDLE WINAPI TraCreateFileW(LPCWSTR path, DWORD access, DWORD share,
    LPSECURITY_ATTRIBUTES security, DWORD creation, DWORD flags, HANDLE model)
{
    int volume = volume_number(path);
    return volume >= 0 ? open_volume(volume, access, creation)
        : CreateFileW(path, access, share, security, creation, flags, model);
}

TRA_API BOOL WINAPI TraReadFile(HANDLE handle, LPVOID buffer, DWORD count, LPDWORD transferred, LPOVERLAPPED async)
{
    std::unique_lock<std::mutex> lock(mutex);
    auto item = handles.find(handle);
    if (item == handles.end()) {
        lock.unlock();
        return ReadFile(handle, buffer, count, transferred, async);
    }
    if (transferred)
        *transferred = 0;
    try {
        auto& file = item->second;
        uint64_t position = async ? (uint64_t(async->OffsetHigh) << 32) | async->Offset : file.position;
        uint64_t size = archive().size(file.volume);
        auto length = static_cast<DWORD>(position < size ? std::min<uint64_t>(count, size - position) : 0);
        if (length)
            archive().copy(uint64_t(file.volume) * volume_bytes + position, static_cast<uint8_t*>(buffer), length);
        if (transferred)
            *transferred = length;
        if (async) {
            async->Internal = 0;
            async->InternalHigh = length;
            if (async->hEvent) SetEvent(reinterpret_cast<HANDLE>(reinterpret_cast<uintptr_t>(async->hEvent) & ~uintptr_t{1}));
        } else {
            file.position += length;
        }
        return TRUE;
    } catch (...) {
        SetLastError(ERROR_INVALID_DATA);
        return FALSE;
    }
}

TRA_API DWORD WINAPI TraSetFilePointer(HANDLE handle, LONG low, PLONG high, DWORD method)
{
    std::lock_guard<std::mutex> lock(mutex);
    auto item = handles.find(handle);
    if (item == handles.end())
        return SetFilePointer(handle, low, high, method);
    int64_t next = high ? int64_t(*high) * 0x100000000LL + uint32_t(low) : low;
    auto& file = item->second;
    if (method == FILE_CURRENT) next += file.position;
    else if (method == FILE_END) next += archive().size(file.volume);
    else if (method != FILE_BEGIN) { SetLastError(ERROR_INVALID_PARAMETER); return INVALID_SET_FILE_POINTER; }
    if (next < 0 || uint64_t(next) > UINT32_MAX) {
        SetLastError(ERROR_NEGATIVE_SEEK);
        return INVALID_SET_FILE_POINTER;
    }
    file.position = static_cast<uint64_t>(next);
    if (high) *high = 0;
    SetLastError(NO_ERROR);
    return static_cast<DWORD>(next);
}

TRA_API DWORD WINAPI TraGetFileSize(HANDLE handle, LPDWORD high)
{
    std::lock_guard<std::mutex> lock(mutex);
    auto item = handles.find(handle);
    if (item == handles.end())
        return GetFileSize(handle, high);
    if (high) *high = 0;
    return archive().size(item->second.volume);
}

TRA_API DWORD WINAPI TraGetFileType(HANDLE handle)
{
    std::lock_guard<std::mutex> lock(mutex);
    return handles.count(handle) ? FILE_TYPE_DISK : GetFileType(handle);
}

TRA_API DWORD WINAPI TraGetFileAttributesW(LPCWSTR path)
{
    return volume_number(path) >= 0 ? FILE_ATTRIBUTE_READONLY : GetFileAttributesW(path);
}

TRA_API BOOL WINAPI TraGetOverlappedResult(HANDLE handle, LPOVERLAPPED async, LPDWORD count, BOOL wait)
{
    std::unique_lock<std::mutex> lock(mutex);
    if (!handles.count(handle)) {
        lock.unlock();
        return GetOverlappedResult(handle, async, count, wait);
    }
    *count = static_cast<DWORD>(async->InternalHigh);
    return TRUE;
}

TRA_API BOOL WINAPI TraCloseHandle(HANDLE handle)
{
    std::lock_guard<std::mutex> lock(mutex);
    handles.erase(handle);
    return CloseHandle(handle);
}
