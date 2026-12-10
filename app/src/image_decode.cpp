//
//  image_decode.cpp
//  Equinox
//

#include "image_decode.hpp"

#include <borealis/extern/nanovg/stb_image.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace {

// A few kilobytes can say they are a picture of 12000 x 12000: that is not decoded.
constexpr int64_t kMaxPixels = 16 * 1000 * 1000;
// Read whole into memory up to this size; a bigger file is decoded from the file.
constexpr long kWholeReadBytes = 4 * 1024 * 1024;

bool decodable(const DecodedImage& image) {
    return image.width > 0 && image.height > 0 &&
           static_cast<int64_t>(image.width) * image.height <= kMaxPixels;
}

std::shared_ptr<unsigned char> stbPixels(unsigned char* px) {
    return std::shared_ptr<unsigned char>(px, [](unsigned char* p) {
        if (p)
            stbi_image_free(p);
    });
}

// Each target pixel is the average of the source pixels under it. Enough for
// the factors used here (above 1:1, rarely past 1:6).
std::shared_ptr<unsigned char> shrink(const unsigned char* src, int sw, int sh, int dw, int dh) {
    auto* dst = static_cast<unsigned char*>(std::malloc(static_cast<size_t>(dw) * dh * 4));
    if (!dst)
        return nullptr;
    std::vector<int> xs(dw + 1);
    for (int x = 0; x <= dw; x++)
        xs[x] = static_cast<int>(static_cast<int64_t>(x) * sw / dw);
    for (int y = 0; y < dh; y++) {
        const int y0 = static_cast<int>(static_cast<int64_t>(y) * sh / dh);
        const int y1 = std::max(y0 + 1, static_cast<int>(static_cast<int64_t>(y + 1) * sh / dh));
        unsigned char* out = dst + static_cast<size_t>(y) * dw * 4;
        for (int x = 0; x < dw; x++) {
            const int x0 = xs[x];
            const int x1 = std::max(x0 + 1, xs[x + 1]);
            uint32_t sum[4] = {0, 0, 0, 0};
            for (int sy = y0; sy < y1; sy++) {
                const unsigned char* in = src + (static_cast<size_t>(sy) * sw + x0) * 4;
                for (int sx = x0; sx < x1; sx++, in += 4) {
                    sum[0] += in[0];
                    sum[1] += in[1];
                    sum[2] += in[2];
                    sum[3] += in[3];
                }
            }
            const uint32_t n = static_cast<uint32_t>((y1 - y0) * (x1 - x0));
            for (int c = 0; c < 4; c++)
                out[x * 4 + c] = static_cast<unsigned char>((sum[c] + n / 2) / n);
        }
    }
    return std::shared_ptr<unsigned char>(dst, [](unsigned char* p) { std::free(p); });
}

DecodedImage fitted(std::shared_ptr<unsigned char> pixels, DecodedImage image, int minW, int minH) {
    if (!pixels || image.width <= 0 || image.height <= 0)
        return {};
    image.pixels = pixels;
    if (minW <= 0 || minH <= 0)
        return image;

    // The smallest size that still covers minW x minH; a very long or very
    // tall picture would stay almost whole that way, so its longer side is
    // no more than twice the larger of the two.
    const float longest = 2.0f * std::max(minW, minH);
    const float scale = std::min(std::max(static_cast<float>(minW) / image.width,
                                          static_cast<float>(minH) / image.height),
                                 longest / std::max(image.width, image.height));
    if (scale >= 1.0f)
        return image;
    const int w = std::max(1, static_cast<int>(image.width * scale + 0.5f));
    const int h = std::max(1, static_cast<int>(image.height * scale + 0.5f));
    if (auto small = shrink(pixels.get(), image.width, image.height, w, h)) {
        image.pixels = small;
        image.width = w;
        image.height = h;
    }
    return image;
}

} // namespace

DecodedImage decodeImageFile(const std::string& path, int minW, int minH) {
    // A covers' file is read once, whole, and decoded from memory: the header and the pixels
    // come from the same bytes, not from two opens. A bigger file is decoded from the file.
    if (FILE* file = std::fopen(path.c_str(), "rb")) {
        std::string data;
        if (std::fseek(file, 0, SEEK_END) == 0) {
            const long size = std::ftell(file);
            if (size > 0 && size <= kWholeReadBytes && std::fseek(file, 0, SEEK_SET) == 0) {
                data.resize(static_cast<size_t>(size));
                data.resize(std::fread(&data[0], 1, data.size(), file));
            }
        }
        std::fclose(file);
        if (!data.empty())
            return decodeImageData(data, minW, minH);
    }

    DecodedImage image;
    int channels = 0;
    if (!stbi_info(path.c_str(), &image.width, &image.height, &channels) || !decodable(image))
        return {};
    auto pixels = stbPixels(stbi_load(path.c_str(), &image.width, &image.height, &channels, 4));
    return fitted(pixels, image, minW, minH);
}

DecodedImage decodeImageData(const std::string& data, int minW, int minH) {
    DecodedImage image;
    int channels = 0;
    if (!stbi_info_from_memory(reinterpret_cast<const unsigned char*>(data.data()), static_cast<int>(data.size()),
                               &image.width, &image.height, &channels) ||
        !decodable(image))
        return {};
    auto pixels = stbPixels(stbi_load_from_memory(reinterpret_cast<const unsigned char*>(data.data()),
                                                  static_cast<int>(data.size()), &image.width, &image.height,
                                                  &channels, 4));
    return fitted(pixels, image, minW, minH);
}

DecodedImage decodeIfWanted(const ImageTicket& ticket, unsigned wanted, const std::string& path,
                            int minW, int minH) {
    if (ticket->load() != wanted)
        return {};
    return decodeImageFile(path, minW, minH);
}
