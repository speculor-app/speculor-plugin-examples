// wmv_bgs on its CPU path: Enable Weight off weighs the three frames alike, a
// BGR frame makes the mask its RGB twin makes, a float frame is refused, and
// the detect mask is read as one byte a pixel at the frames' size or not at
// all. The GPU path is the engine's when a device is lent; this runs the
// fallback every machine has.

#include <testing/fake_host.h>
#include <testing/plugin_under_test.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

int failures = 0;

void check(bool cond, const std::string& what) {
    std::printf("  %-62s %s\n", what.c_str(), cond ? "ok" : "FAIL");
    if (!cond) ++failures;
}

constexpr uint32_t kW = 64, kH = 32;
constexpr int kFrames = 5;

struct Image {
    uint32_t w = 0, h = 0, channels = 1;
    SpcPixelFormat format = SPC_PIXEL_FORMAT_GRAY8;
    std::vector<uint8_t> px;
};

// frame n: a 12-pixel square from x0, moving 3 pixels a frame, on a dark
// background; in colour only its red is brighter
Image scene(SpcPixelFormat format, int n, uint32_t x0 = 4) {
    const uint32_t channels = format == SPC_PIXEL_FORMAT_GRAY8 ? 1 : 3;
    Image m{kW, kH, channels, format, std::vector<uint8_t>(static_cast<size_t>(kW) * kH * channels, 30)};
    const size_t red = format == SPC_PIXEL_FORMAT_BGR24 ? 2 : 0;
    for (uint32_t y = 10; y < 22; ++y)
        for (uint32_t x = x0 + 3u * n; x < x0 + 12u + 3u * n && x < kW; ++x)
            m.px[(static_cast<size_t>(y) * kW + x) * channels + red] = 220;
    return m;
}

SpcFrame frame_of(Image& m) {
    SpcFrame f{};
    f.data = m.px.data();
    f.width = m.w;
    f.height = m.h;
    f.stride = m.w * m.channels;
    f.format = m.format;
    f.gpu_flags = SPC_GPU_FLAG_CPU_VALID;
    return f;
}

class Node {
public:
    bool open(const char* path) {
        if (!p_.load(path) || !p_.create()) return false;
        host_.serve_tables(p_.descriptor());
        p_.set_host_services(host_.services());
        return true;
    }
    bool set(const char* name, float value) {
        SpcParameterDesc d{};
        if (p_.get_parameter(name, &d) != 0) return false;
        if (d.type == SPC_PARAM_BOOL) d.bool_val.value = value != 0.0f;
        else d.float_val.value = value;
        return p_.set_parameter(name, &d) == 0;
    }
    bool start() { return p_.start() == 0; }
    ~Node() {
        p_.stop();
        p_.destroy();
    }

    // the mask the frame makes, with the detect mask when given; its return code
    int step(Image& frame, Image* detect, std::vector<uint8_t>& mask) {
        SpcFrame f = frame_of(frame);
        SpcFrame m{};
        SpcData in[2]{};
        in[0].type = SPC_DATA_FRAME;
        in[0].frame = &f;
        if (detect) {
            m = frame_of(*detect);
            in[1].type = SPC_DATA_FRAME;
            in[1].frame = &m;
        }
        SpcData out[2]{};
        const int rc = p_.process(in, 2, out, 2);
        mask.clear();
        const SpcFrame* o = out[0].frame;
        if (rc == 0 && o && o->data)
            for (uint32_t y = 0; y < o->height; ++y)
                mask.insert(mask.end(), o->data + static_cast<size_t>(y) * o->stride,
                            o->data + static_cast<size_t>(y) * o->stride + o->width);
        return rc;
    }

    // the last of kFrames masks of the moving square
    std::vector<uint8_t> run(SpcPixelFormat format, Image* detect = nullptr, uint32_t x0 = 4) {
        std::vector<uint8_t> mask;
        for (int n = 0; n < kFrames; ++n) {
            Image f = scene(format, n, x0);
            if (step(f, detect, mask) != 0) return {};
        }
        return mask;
    }

    const std::vector<std::string>& log() const { return host_.log_lines(); }

private:
    spc::testing::PluginUnderTest p_;
    spc::testing::FakeHost host_;
};

size_t foreground(const std::vector<uint8_t>& mask) {
    size_t n = 0;
    for (uint8_t v : mask) n += v != 0;
    return n;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <path-to-wmv_bgs>\n", argv[0]);
        return 2;
    }
    const char* path = argv[1];

    {
        std::printf("Enable Weight off\n");
        Node weighed, alike;
        // weighed by these, the newest frame alone counts and nothing varies
        const bool ok = weighed.open(path) && weighed.set("weight1", 1.0f) && weighed.set("weight2", 0.0f)
                        && weighed.set("weight3", 0.0f) && weighed.start()
                        && alike.open(path) && alike.set("enable_weight", 0.0f) && alike.set("weight1", 1.0f)
                        && alike.set("weight2", 0.0f) && alike.set("weight3", 0.0f) && alike.start();
        check(ok, "starts");
        check(ok && foreground(weighed.run(SPC_PIXEL_FORMAT_GRAY8)) == 0, "with it on, the weights count");
        check(ok && foreground(alike.run(SPC_PIXEL_FORMAT_GRAY8)) > 0, "with it off, the three frames weigh alike");
    }
    {
        std::printf("a BGR frame\n");
        Node rgb, bgr;
        const bool ok = rgb.open(path) && rgb.start() && bgr.open(path) && bgr.start();
        const auto a = ok ? rgb.run(SPC_PIXEL_FORMAT_RGB24) : std::vector<uint8_t>{};
        const auto b = ok ? bgr.run(SPC_PIXEL_FORMAT_BGR24) : std::vector<uint8_t>{};
        check(foreground(a) > 0, "the square is found in its RGB twin");
        check(!a.empty() && a == b, "makes the mask its RGB twin makes");
    }
    {
        std::printf("a float frame\n");
        Node node;
        check(node.open(path) && node.start(), "starts");
        Image f{16, 8, 4, SPC_PIXEL_FORMAT_FLOAT32, std::vector<uint8_t>(16 * 8 * 4)};
        std::vector<uint8_t> mask;
        check(node.step(f, nullptr, mask) != 0, "is refused");
    }
    {
        std::printf("a detect mask of another size\n");
        Node node;
        check(node.open(path) && node.start(), "starts");
        // as many pixels as a frame's, all hidden
        Image detect{kH, kW, 1, SPC_PIXEL_FORMAT_GRAY8, std::vector<uint8_t>(static_cast<size_t>(kW) * kH, 0)};
        check(foreground(node.run(SPC_PIXEL_FORMAT_GRAY8, &detect)) > 0, "is not used");
        bool said = false;
        for (const auto& line : node.log()) said = said || line.find("detect mask") != std::string::npos;
        check(said, "says so");
    }
    {
        std::printf("a colour detect mask\n");
        Node node;
        check(node.open(path) && node.start(), "starts");
        // the left half hidden, the right half shown
        Image detect{kW, kH, 3, SPC_PIXEL_FORMAT_RGB24, std::vector<uint8_t>(static_cast<size_t>(kW) * kH * 3, 0)};
        for (uint32_t y = 0; y < kH; ++y)
            std::memset(&detect.px[(static_cast<size_t>(y) * kW + kW / 2) * 3], 255, kW / 2 * 3);
        const auto mask = node.run(SPC_PIXEL_FORMAT_GRAY8, &detect, kW / 2 + 2);
        size_t left = 0;
        for (uint32_t y = 0; y < kH && !mask.empty(); ++y)
            for (uint32_t x = 0; x < kW / 2; ++x) left += mask[static_cast<size_t>(y) * kW + x] != 0;
        check(foreground(mask) > 0, "shows the square where it is white");
        check(!mask.empty() && left == 0, "hides where it is black");
    }

    std::printf("%s\n", failures ? "FAILED" : "PASSED");
    return failures ? 1 : 0;
}
