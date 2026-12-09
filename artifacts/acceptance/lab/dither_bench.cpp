#include <OpenImageIO/imageio.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <vector>

using namespace OIIO;

int
main(int argc, char** argv)
{
    int W       = argc > 2 ? atoi(argv[2]) : 2048;
    int H       = argc > 3 ? atoi(argv[3]) : 2048;
    int C       = argc > 4 ? atoi(argv[4]) : 3;
    int threads = argc > 1 ? atoi(argv[1]) : 16;
    OIIO::attribute("threads", threads);
    std::vector<float> buf((size_t)W * H * C, 0.5f);
    for (int rep = 0; rep < 5; ++rep) {
        auto t0 = std::chrono::steady_clock::now();
        OIIO::add_dither(C, W, H, 1, buf.data(), C * int(sizeof(float)),
                         C * int(sizeof(float)) * W,
                         C * int(sizeof(float)) * W * H, 1.0f / 255.0f, -1,
                         -1, 12345u, 0, 0, 0, 0);
        auto t1 = std::chrono::steady_clock::now();
        double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        std::printf("threads=%d %dx%dx%d rep=%d add_dither=%.2f ms\n", threads,
                    W, H, C, rep, ms);
    }
    volatile float sink = 0.0f;
    for (float v : buf)
        sink += v;
    std::printf("sink=%f\n", float(sink));
    return 0;
}
