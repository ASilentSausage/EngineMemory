#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

// The build system defines ENGINE_MEMORY_DEBUG for Debug configurations.
#if defined(ENGINE_MEMORY_DEBUG) && ENGINE_MEMORY_DEBUG
inline constexpr bool kEngineMemoryDebug = true;
#else
inline constexpr bool kEngineMemoryDebug = false;
#endif

namespace engine::memory {

// ---------------------------------------------------------------------------
// Small pool limits
// ---------------------------------------------------------------------------
inline constexpr std::size_t kSmallMaxObjectSize = 512;
inline constexpr std::size_t kSmallMaxAlignment = 16;
inline constexpr std::size_t kObjectHeaderSize = 16; // see ObjectHeader
inline constexpr std::size_t kArenaBlockSize = 64 * 1024;
inline constexpr std::size_t kArenaBlockAlignment = 64 * 1024;
inline constexpr std::size_t kTlsRefillBatch = 64;
inline constexpr std::size_t kTlsFlushThreshold = 512;

// Total block sizes (ObjectHeader is stored in the first 16 bytes of a block).
// All sizes are multiples of 16 so that the payload stays 16-byte aligned.
// The last bin must cover kSmallMaxObjectSize + kObjectHeaderSize (528).
inline constexpr std::array<std::size_t, 14> kBinSizes = {
    32, 48, 64, 80, 96, 128, 160, 192, 256, 320, 384, 448, 512, 528};
inline constexpr std::size_t kBinCount = kBinSizes.size();

// ---------------------------------------------------------------------------
// GC limits
// ---------------------------------------------------------------------------
inline constexpr std::uint8_t kGcMaxGeneration = 255;
inline constexpr std::uint32_t kGcPromotionAge = 2;

// ---------------------------------------------------------------------------
// Large pool limits
// ---------------------------------------------------------------------------
inline constexpr std::size_t kLargeChunkAlignment = 64 * 1024;
inline constexpr std::array<std::size_t, 3> kLargeChunkSizes = {
    64 * 1024, 128 * 1024, 256 * 1024};
inline constexpr std::size_t kLargeChunkClassCount = kLargeChunkSizes.size();
inline constexpr std::uint32_t kChunkMagic = 0x4D50434Bu; // 'MPCK'

constexpr std::size_t alignUp(std::size_t value, std::size_t alignment) noexcept {
    return (value + alignment - 1) / alignment * alignment;
}

constexpr bool isPowerOfTwo(std::size_t value) noexcept {
    return value != 0 && (value & (value - 1)) == 0;
}

// Lookup table indexed by ceil((userBytes + ObjectHeader) / 16).
// Entries beyond the supported range map to kBinCount.
inline constexpr std::size_t kBinTableSize =
    (kSmallMaxObjectSize + kObjectHeaderSize + 15) / 16 + 1;

inline constexpr std::array<std::uint8_t, kBinTableSize> makeBinTable() {
    std::array<std::uint8_t, kBinTableSize> table{};
    table.fill(static_cast<std::uint8_t>(kBinCount));
    for (std::size_t idx = 0; idx < kBinTableSize; ++idx) {
        const std::size_t needed = idx * 16;
        for (std::size_t bin = 0; bin < kBinCount; ++bin) {
            if (kBinSizes[bin] >= needed) {
                table[idx] = static_cast<std::uint8_t>(bin);
                break;
            }
        }
    }
    return table;
}

inline constexpr std::array<std::uint8_t, kBinTableSize> kBinTable =
    makeBinTable();

// Returns the bin whose total block size can hold `userBytes + ObjectHeader`.
// Returns kBinCount when the request does not fit in the small pool.
inline std::size_t sizeToBin(std::size_t userBytes) noexcept {
    if (userBytes > kSmallMaxObjectSize) {
        return kBinCount;
    }
    const std::size_t idx = (userBytes + kObjectHeaderSize + 15) >> 4;
    return kBinTable[idx];
}

} // namespace engine::memory
