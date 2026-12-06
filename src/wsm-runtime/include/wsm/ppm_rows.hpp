#pragma once
#include <algorithm>
#include <cstdint>
#include <istream>
#include <limits>
#include <utility>
#include <vector>

namespace wsm::runtime {

// A window origin and its extent are scaled separately to match the guest crop.
inline std::pair<int, int> clipped_rows(int y, int height, double scale, int framebuffer_height) {
    const int64_t top = static_cast<int64_t>(y * scale);
    const int64_t rows = static_cast<int64_t>(height * scale);
    return {static_cast<int>(std::clamp<int64_t>(top, 0, framebuffer_height)),
            static_cast<int>(std::clamp<int64_t>(top + rows, 0, framebuffer_height))};
}

inline bool read_ppm_rows(std::istream& file, int width, int height, int first, int end,
                          int sample_x, int sample_y, uint8_t (&key)[3], std::vector<uint8_t>& pixels) {
    if (width <= 0 || height <= 0 || first < 0 || first >= end || end > height) return false;
    if (sample_x >= 0 && (sample_x >= width || sample_y < 0 || sample_y >= height)) return false;
    const auto stride = static_cast<std::streamoff>(width) * 3;
    if (stride > std::numeric_limits<std::streamoff>::max() / height) return false;
    const auto sample_byte = static_cast<std::streamoff>(sample_x) * 3;
    uint8_t rgb[3];
    const bool separate_sample = sample_x >= 0 && (sample_y < first || sample_y >= end);
    if (first != 0 || end != height) {
        const auto start = file.tellg();
        file.seekg(0, std::ios::end);
        if (!file || file.tellg() - start < stride * height) return false;
        if (separate_sample) {
            file.seekg(start + stride * sample_y + sample_byte);
            if (!file.read(reinterpret_cast<char*>(rgb), sizeof(rgb))) return false;
        }
        file.seekg(start + stride * first);
    }
    pixels.resize(static_cast<size_t>(stride * (end - first)));
    if (!file.read(reinterpret_cast<char*>(pixels.data()), pixels.size())) return false;
    if (sample_x >= 0) {
        const auto* sample = separate_sample ? rgb : pixels.data() + stride * (sample_y - first) + sample_byte;
        key[0] = sample[2]; key[1] = sample[1]; key[2] = sample[0];
    }
    return true;
}

} // namespace wsm::runtime
