// Generate a smooth 16-bit RGB "sky with concentric rings" test image.
#include <OpenImageIO/imageio.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

using namespace OIIO;

int
main(int argc, char** argv)
{
    const char* out = argc > 1 ? argv[1] : "sky_rgb16.tif";
    int W           = argc > 2 ? std::atoi(argv[2]) : 1024;
    int H           = argc > 3 ? std::atoi(argv[3]) : 1024;
    std::vector<uint16_t> pixels(size_t(W) * H * 3);
    const double cx = W * 0.5;
    const double cy = H * 0.46;
    const double rmax = std::max(W, H) * 0.72;
    const double top[3]     = {0.10, 0.22, 0.45};  // deep blue zenith
    const double horizon[3] = {0.98, 0.72, 0.45};  // warm horizon
    const double glow[3]    = {0.55, 0.45, 0.30};
    for (int y = 0; y < H; ++y) {
        double vertical = double(y) / std::max(1, H - 1);
        for (int x = 0; x < W; ++x) {
            double dx = x - cx, dy = y - cy;
            double r = std::sqrt(dx * dx + dy * dy);
            double t = std::min(1.0, r / rmax);
            double radial = 0.5 + 0.5 * std::cos(M_PI * t);
            for (int c = 0; c < 3; ++c) {
                double base = top[c] * (1.0 - vertical)
                              + horizon[c] * vertical;
                double value = std::clamp(base + radial * glow[c], 0.0, 1.0);
                pixels[(size_t(y) * W + x) * 3 + c]
                    = uint16_t(std::lround(value * 65535.0));
            }
        }
    }
    ImageSpec spec(W, H, 3, TypeDesc::UINT16);
    auto outp = ImageOutput::create(out);
    if (!outp) {
        std::fprintf(stderr, "no output plugin for %s\n", out);
        return 2;
    }
    if (!outp->open(out, spec)) {
        std::fprintf(stderr, "open failed: %s\n", outp->geterror().c_str());
        return 3;
    }
    bool ok = outp->write_image(TypeDesc::UINT16, pixels.data());
    ok &= outp->close();
    if (!ok) {
        std::fprintf(stderr, "write failed: %s\n", outp->geterror().c_str());
        return 4;
    }
    std::printf("wrote %s %dx%d RGB uint16\n", out, W, H);
    return 0;
}
