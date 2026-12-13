#include <array>
#include <cstdio>
#include <fstream>
#include <string>
#include <string_view>

#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#endif

#if defined(_WIN32)
extern "C" int wmain(int argc, wchar_t** argv) {
    using View = std::wstring_view;
    constexpr std::array expected{View{L""},         View{L"two words"},   View{L"say \"hello\""},
                                  View{L"日本語📁"}, View{L"end slash\\"}, View{L"mix\\\"quote"},
                                  View{L"$HOME * &"}};
    _setmode(_fileno(stdout), _O_BINARY);
    _setmode(_fileno(stderr), _O_BINARY);
#else
int main(int argc, char** argv) {
    using View = std::string_view;
    constexpr std::array expected{View{""},         View{"two words"},   View{"say \"hello\""},
                                  View{"日本語📁"}, View{"end slash\\"}, View{"mix\\\"quote"},
                                  View{"$HOME * &"}};
#endif
    if (argc != static_cast<int>(expected.size()) + 1) {
        return 2;
    }
    for (std::size_t i = 0; i < expected.size(); ++i) {
        if (View{argv[i + 1]} != expected[i]) {
            return 3;
        }
    }
    std::string marker;
    std::ifstream file{"marker.txt"};
    if (!(file >> marker) || (marker != "child" && marker != "parent")) {
        return 4;
    }
    if (std::getchar() != EOF) {
        return 5;
    }
    std::fputs(marker.c_str(), stdout);
    std::fputs("\r\n", stdout);
    std::fputc(0, stdout);
    // Fill both pipes to catch a reader that waits for either stream to close first.
    const std::string errors(50000, 'e');
    const std::string output(50000, 'o');
    for (int i = 0; i < 3; ++i) {
        std::fwrite(errors.data(), 1, errors.size(), stderr);
        std::fflush(stderr);
        std::fwrite(output.data(), 1, output.size(), stdout);
        std::fflush(stdout);
    }
    std::fputc(0xFF, stderr);
    return 23;
}
