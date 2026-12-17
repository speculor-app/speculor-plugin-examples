// bbox_display draws its boxes on every frame format it accepts as they are
// meant to look: on 16-bit and float frames brought to 8 bits by their range,
// in the frame's own channel order, opaque, and after a resize at the size
// they are shown.

#include <testing/fake_host.h>
#include <testing/plugin_under_test.h>

#include <speculor/schema_storage.h>
#include <speculor/table_helpers.h>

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

struct Image {
    uint32_t w = 0, h = 0, stride = 0;
    SpcPixelFormat format = SPC_PIXEL_FORMAT_GRAY8;
    std::vector<uint8_t> px;
};

Image image(uint32_t w, uint32_t h, SpcPixelFormat format, uint32_t bytes_per_pixel) {
    Image m;
    m.w = w;
    m.h = h;
    m.format = format;
    m.stride = w * bytes_per_pixel;
    m.px.assign(static_cast<size_t>(m.stride) * h, 0);
    return m;
}

bool set(spc::testing::PluginUnderTest& p, const char* name, int32_t value) {
    SpcParameterDesc d{};
    if (p.get_parameter(name, &d) != 0) return false;
    if (d.type == SPC_PARAM_BOOL) d.bool_val.value = value;
    else if (d.type == SPC_PARAM_COLOR) d.color_val.value = static_cast<uint32_t>(value);
    else d.int_val.value = value;
    return p.set_parameter(name, &d) == 0;
}

class Node {
public:
    bool open(const char* path, uint32_t color, bool resize = false, int32_t out_w = 0, int32_t out_h = 0) {
        if (!p_.load(path) || !p_.create()) return false;
        host_.serve_tables(p_.descriptor());
        p_.set_host_services(host_.services());
        if (!set(p_, "color", static_cast<int32_t>(color)) || !set(p_, "thickness", 1) || !set(p_, "show_info", 0))
            return false;
        if (resize && (!set(p_, "resize_enable", 1) || !set(p_, "resize_width", out_w)
                       || !set(p_, "resize_height", out_h)))
            return false;
        const SpcField fields[] = {
            {"x", SPC_FIELD_FLOAT}, {"y", SPC_FIELD_FLOAT}, {"w", SPC_FIELD_FLOAT},
            {"h", SPC_FIELD_FLOAT}, {"confidence", SPC_FIELD_FLOAT},
        };
        for (const auto& f : fields) schema_.add_field(f.id, f.type);
        uint32_t off[5]{};
        uint32_t stride = 0;
        spc_schema_compute_offsets(schema_.get(), off, &stride);
        spc_table_init(&boxes_, stride, schema_.get());
        if (spc_table_resize(&boxes_, 1) != 0) return false;
        // a box from a quarter to three quarters of the frame
        spc_table_set_float(&boxes_, 0, off[0], 0.25f);
        spc_table_set_float(&boxes_, 0, off[1], 0.25f);
        spc_table_set_float(&boxes_, 0, off[2], 0.5f);
        spc_table_set_float(&boxes_, 0, off[3], 0.5f);
        spc_table_set_float(&boxes_, 0, off[4], 0.9f);
        host_.as_input(0, boxes_);
        return p_.start() == 0;
    }

    ~Node() {
        p_.stop();
        p_.destroy();
        spc_table_free(&boxes_);
    }

    // the frame drawn on, or nothing
    const SpcFrame* draw(Image& m) {
        frame_ = SpcFrame{};
        frame_.data = m.px.data();
        frame_.width = m.w;
        frame_.height = m.h;
        frame_.stride = m.stride;
        frame_.format = m.format;
        frame_.gpu_flags = SPC_GPU_FLAG_CPU_VALID;
        SpcData in[2]{};
        in[0].type = SPC_DATA_TABLE;
        in[0].table = &boxes_;
        in[1].type = SPC_DATA_FRAME;
        in[1].frame = &frame_;
        out_[0] = SpcData{};
        if (p_.process(in, 2, out_, 1) != 0 || out_[0].type != SPC_DATA_FRAME || !out_[0].frame) return nullptr;
        return out_[0].frame;
    }

private:
    spc::testing::PluginUnderTest p_;
    spc::testing::FakeHost host_;
    spc::SchemaStorage schema_;
    SpcTable boxes_{};
    SpcFrame frame_{};
    SpcData out_[1]{};
};

const uint8_t* at(const SpcFrame* f, uint32_t x, uint32_t y, uint32_t bytes_per_pixel) {
    return f->data + static_cast<size_t>(y) * f->stride + static_cast<size_t>(x) * bytes_per_pixel;
}

constexpr uint32_t kGreen = 0x00FF00FFu;
constexpr uint32_t kRed = 0xFF0000FFu;

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <path-to-bbox_display>\n", argv[0]);
        return 2;
    }
    const char* path = argv[1];

    {
        std::printf("a 16-bit grey frame\n");
        Node node;
        check(node.open(path, kGreen), "starts");
        Image m = image(100, 80, SPC_PIXEL_FORMAT_GRAY16, 2);
        for (size_t i = 0; i < m.px.size(); i += 2) {
            const uint16_t level = 32768;
            std::memcpy(&m.px[i], &level, 2);
        }
        const SpcFrame* f = node.draw(m);
        check(f && f->format == SPC_PIXEL_FORMAT_RGB24 && at(f, 5, 5, 3)[0] == 128,
              "comes out at its level, scaled to 8 bits");
    }
    {
        std::printf("a float frame\n");
        Node node;
        check(node.open(path, kGreen), "starts");
        Image m = image(100, 80, SPC_PIXEL_FORMAT_FLOAT32, 4);
        for (uint32_t y = 0; y < m.h; ++y)
            for (uint32_t x = m.w / 2; x < m.w; ++x) {
                const float level = 1.0f;
                std::memcpy(&m.px[static_cast<size_t>(y) * m.stride + x * 4], &level, 4);
            }
        const SpcFrame* f = node.draw(m);
        check(f && at(f, 5, 5, 3)[0] == 0 && at(f, 95, 5, 3)[0] == 255, "comes out stretched over its range");
    }
    {
        std::printf("a 16-bit colour frame\n");
        Node node;
        check(node.open(path, kGreen), "starts");
        Image m = image(100, 80, SPC_PIXEL_FORMAT_RGB48, 6);
        const SpcFrame* f = node.draw(m);
        const uint8_t* edge = f ? at(f, 25, 40, 3) : nullptr;
        check(f && f->format == SPC_PIXEL_FORMAT_RGB24 && edge[0] == 0 && edge[1] == 255 && edge[2] == 0,
              "has its boxes in their colour");
    }
    {
        std::printf("a BGR frame\n");
        Node node;
        check(node.open(path, kRed), "starts");
        Image m = image(100, 80, SPC_PIXEL_FORMAT_BGR24, 3);
        const SpcFrame* f = node.draw(m);
        const uint8_t* edge = f ? at(f, 25, 40, 3) : nullptr;
        check(f && edge[0] == 0 && edge[2] == 255, "has its boxes in their colour, blue first");
    }
    {
        std::printf("an RGBA frame\n");
        Node node;
        check(node.open(path, kGreen), "starts");
        Image m = image(100, 80, SPC_PIXEL_FORMAT_RGBA32, 4);
        const SpcFrame* f = node.draw(m);
        check(f && at(f, 25, 40, 4)[1] == 255 && at(f, 25, 40, 4)[3] == 255, "has opaque boxes");
    }
    {
        std::printf("a resize\n");
        Node node;
        check(node.open(path, kGreen, true, 300, 200), "starts");
        Image m = image(100, 100, SPC_PIXEL_FORMAT_RGB24, 3);
        const SpcFrame* f = node.draw(m);
        // the image is shown 200 x 200 from x = 50, so the box's left edge is at x = 100
        check(f && f->width == 300 && f->height == 200, "letterboxes the frame");
        check(f && at(f, 100, 100, 3)[1] == 255 && at(f, 101, 100, 3)[1] == 0 && at(f, 99, 100, 3)[1] == 0,
              "draws its boxes at the size they are shown");
    }
    {
        std::printf("a resize to a picture of no pixels\n");
        Node node;
        check(node.open(path, kGreen, true, 32, 32), "starts");
        Image m = image(1, 1000, SPC_PIXEL_FORMAT_RGB24, 3);
        const SpcFrame* f = node.draw(m);
        check(f && f->width == 32 && f->height == 32, "leaves the bars");
    }

    std::printf("%s\n", failures ? "FAILED" : "PASSED");
    return failures ? 1 : 0;
}
