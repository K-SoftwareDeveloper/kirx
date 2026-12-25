#include "fixtures.hpp"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#if __has_include(<stb_image_write.h>)
#include <stb_image_write.h>
#else
#include <stb/stb_image_write.h>
#endif

namespace image_test {
bool make_fixtures() noexcept {
    const unsigned char rgba[] = {
        0, 32, 0, 255, 0, 96, 0, 255,
        0, 160, 0, 255, 0, 224, 0, 255
    };
    const unsigned char white[] = {255, 255, 255};
    const float hdr[] = {2.0F, 1.0F, 0.5F};
    return stbi_write_png("fixture.png", 2, 2, 4, rgba, 8) != 0
        && stbi_write_jpg("fixture.jpg", 1, 1, 3, white, 95) != 0
        && stbi_write_hdr("fixture.hdr", 1, 1, 3, hdr) != 0;
}
} // namespace image_test
