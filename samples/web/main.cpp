#include <cstdlib>

int main() {
#if defined(__EMSCRIPTEN__)
    if (!std::getenv("MAQUE_FONT")) {
        setenv("MAQUE_FONT", "/fonts/AlibabaPuHuiTi-3-55-Regular.ttf", 0);
    }
#endif
    // The ES module stays alive after main; JavaScript drives the exported host ABI.
    return 0;
}
