#include "gpu/system24_xenos.h"

// xsdk_add_shaders' header, named after the CMake target (CMakeLists.txt).
#ifndef DAYTONA_SHADERS_HEADER
#define DAYTONA_SHADERS_HEADER "default_shaders.h"
#endif
#include "xsdk/gpu.h"
#include "xsdk/log.h"
#include "xsdk/shader.h"
#include "xsdk/texture.h"
#include DAYTONA_SHADERS_HEADER

#include <algorithm>
#include <chrono>
#include <cstring>
#include <vector>

namespace x360 {
namespace {

constexpr uint32_t kCopies = 2;
constexpr uint32_t kVertexFloats = 4; // x, y (clip space), u, v (1 = the texture's size)
constexpr uint32_t kVertexBytes = kVertexFloats * 4;
constexpr uint32_t kMaxVertices = 1u << 16; // 10922 rectangles a frame; a race frame has a few hundred
constexpr uint32_t kBackdropSize = 32;      // a texture of pen 0, for the backdrop's quad
constexpr uint32_t kFenceTimeoutMs = 1000;

uint64_t now_us() {
    return uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(
                        std::chrono::steady_clock::now().time_since_epoch())
                        .count());
}

const XsdkVertexElement kLayout[] = {
    {XSDK_USAGE_POSITION, 0, XSDK_VERTEX_FLOAT2, 0, 0, {0, 0, 0, 0}, false},
    {XSDK_USAGE_TEXCOORD, 0, XSDK_VERTEX_FLOAT2, 0, 8, {0, 0, 0, 0}, false},
};

} // namespace

struct System24Xenos::State {
    XsdkShader vertex{}, pixel{};
    bool vertex_loaded = false, pixel_loaded = false;
    XsdkSamplerState index_sampler{}, palette_sampler{};
    XsdkTexture textures[kCopies][System24Texels::kTextures]{};
    XsdkTexture palette[kCopies]{};
    XsdkTexture backdrop{};
    bool made[kCopies][System24Texels::kTextures + 1]{};
    bool backdrop_made = false;
    volatile uint32_t *vertices[kCopies]{};
    uint32_t copy = 0;              // this frame's
    uint32_t backdrop_first = 0;    // this frame's vertices: the backdrop quad, then each run's rectangles
    std::vector<uint32_t> run_first, run_count;
    std::vector<float> staging;
};

System24Xenos::System24Xenos() = default;
System24Xenos::~System24Xenos() { close(); }
bool System24Xenos::is_open() const { return s_ != nullptr; }

bool System24Xenos::open() {
    if (s_) return true;
    s_ = new State;
    State &s = *s_;
    auto fail = [&](const char *what, NTSTATUS status) {
        xsdk_log_write("2d layers: %s failed: 0x%08X", what, unsigned(status));
        close();
        return false;
    };
    NTSTATUS status = xsdk_shader_load(&s.vertex, blit_vert.container, blit_vert.container_bytes);
    if (!NT_SUCCESS(status)) return fail("loading blit.vert", status);
    s.vertex_loaded = true;
    const uint32_t stride = kVertexBytes;
    status = xsdk_shader_set_vertex_layout(&s.vertex, kLayout, sizeof kLayout / sizeof kLayout[0], &stride);
    if (!NT_SUCCESS(status)) return fail("the vertex layout", status);
    status = xsdk_shader_load(&s.pixel, system24_frag.container, system24_frag.container_bytes);
    if (!NT_SUCCESS(status)) return fail("loading system24.frag", status);
    s.pixel_loaded = true;
    XsdkSampler index{};
    index.mag_filter = index.min_filter = index.mip_filter = XSDK_FILTER_POINT;
    index.address_u = index.address_v = index.address_w = XSDK_ADDRESS_WRAP; // scrolling wraps at 512
    xsdk_texture_sampler_state(&s.index_sampler, &index);
    XsdkSampler palette{};
    palette.mag_filter = palette.min_filter = palette.mip_filter = XSDK_FILTER_POINT;
    palette.address_u = palette.address_v = palette.address_w = XSDK_ADDRESS_CLAMP;
    xsdk_texture_sampler_state(&s.palette_sampler, &palette);
    for (uint32_t c = 0; c < kCopies; ++c) {
        for (uint32_t t = 0; t < System24Texels::kTextures; ++t) {
            status = xsdk_texture_create(&s.textures[c][t], XSDK_FORMAT_A8R8G8B8, System24Texels::kSize,
                                         System24Texels::kSize, 1, true);
            if (!NT_SUCCESS(status)) return fail("making a layer texture", status);
            s.made[c][t] = true;
        }
        status = xsdk_texture_create(&s.palette[c], XSDK_FORMAT_A8R8G8B8, System24Texels::kPaletteWidth,
                                     System24Texels::kPaletteHeight, 1, true);
        if (!NT_SUCCESS(status)) return fail("making the palette texture", status);
        s.made[c][System24Texels::kTextures] = true;
        s.vertices[c] = xsdk_gpu_alloc(kMaxVertices * kVertexBytes);
        if (!s.vertices[c]) return fail("allocating the vertices", 0);
    }
    status = xsdk_texture_create(&s.backdrop, XSDK_FORMAT_A8R8G8B8, kBackdropSize, kBackdropSize, 1, true);
    if (!NT_SUCCESS(status)) return fail("making the backdrop texture", status);
    s.backdrop_made = true;
    std::vector<uint32_t> pen0(size_t(kBackdropSize) * kBackdropSize, System24Texels::index_texel(0, true));
    xsdk_texture_upload(&s.backdrop, 0, pen0.data(), kBackdropSize * 4);
    xsdk_gpu_invalidate(s.backdrop.address, s.backdrop.size_bytes);
    texels_.set_copies(kCopies);
    texels_.reset();
    xsdk_log_write("2d layers: on the GPU");
    return true;
}

void System24Xenos::close() {
    if (!s_) return;
    State &s = *s_;
    xsdk_gpu_wait(xsdk_gpu_fence(), kFenceTimeoutMs); // nothing queued still reads what is freed below
    for (uint32_t c = 0; c < kCopies; ++c) {
        for (uint32_t t = 0; t < System24Texels::kTextures; ++t)
            if (s.made[c][t]) xsdk_texture_free(&s.textures[c][t]);
        if (s.made[c][System24Texels::kTextures]) xsdk_texture_free(&s.palette[c]);
        if (s.vertices[c]) xsdk_gpu_free(s.vertices[c]);
    }
    if (s.backdrop_made) xsdk_texture_free(&s.backdrop);
    if (s.pixel_loaded) xsdk_shader_free(&s.pixel);
    if (s.vertex_loaded) xsdk_shader_free(&s.vertex);
    delete s_;
    s_ = nullptr;
}

void System24Xenos::reset() {
    texels_.reset();
    texels_.set_copies(kCopies);
}

void System24Xenos::draw_back(const rt::Video &video) {
    if (!s_) return;
    State &s = *s_;
    const uint64_t t0 = now_us();
    s.copy = (s.copy + 1) % kCopies;
    const uint32_t c = s.copy;

    // This copy's textures: the bands it missed, in runs of consecutive bands.
    stats_.tiles += texels_.update(video);
    for (uint32_t t = 0; t < System24Texels::kTextures; ++t) {
        XsdkTexture &texture = s.textures[c][t];
        bool any = false;
        for (uint32_t band = 0; band < System24Texels::kBands;) {
            if (!texels_.band_dirty(c, t, band)) { ++band; continue; }
            uint32_t end = band + 1;
            while (end < System24Texels::kBands && texels_.band_dirty(c, t, end)) ++end;
            xsdk_texture_upload_rows(&texture, 0, band * 8, (end - band) * 8,
                                     texels_.texels(t) + size_t(band) * 8 * System24Texels::kSize,
                                     System24Texels::kSize * 4);
            stats_.bands += end - band;
            any = true;
            band = end;
        }
        if (any) xsdk_gpu_invalidate(texture.address, texture.size_bytes);
    }
    if (texels_.palette_dirty(c)) {
        xsdk_texture_upload(&s.palette[c], 0, texels_.palette(), System24Texels::kPaletteWidth * 4);
        xsdk_gpu_invalidate(s.palette[c].address, s.palette[c].size_bytes);
    }
    texels_.taken(c);

    // The rectangles, as two triangles each: native pixels to clip space (the polygons' viewport).
    frame_.build(video);
    const GpuViewport &vp = viewport_;
    auto cx = [&](float x) { return (vp.off_x + x * vp.scale) / vp.width * 2.0f - 1.0f; };
    auto cy = [&](float y) { return 1.0f - (vp.off_y + y * vp.scale) / vp.height * 2.0f; };
    auto &st = s.staging;
    st.clear();
    auto quad = [&](float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1) {
        const float a[6][4] = {{cx(x0), cy(y0), u0, v0}, {cx(x1), cy(y0), u1, v0}, {cx(x1), cy(y1), u1, v1},
                               {cx(x0), cy(y0), u0, v0}, {cx(x1), cy(y1), u1, v1}, {cx(x0), cy(y1), u0, v1}};
        for (const auto &v : a) st.insert(st.end(), v, v + 4);
    };
    s.backdrop_first = 0;
    quad(0.0f, 0.0f, float(rt::Video::W), float(rt::Video::H), 0.0f, 0.0f, 1.0f, 1.0f);
    s.run_first.clear();
    s.run_count.clear();
    for (const S24Run &run : frame_.runs()) {
        s.run_first.push_back(uint32_t(st.size() / kVertexFloats));
        for (uint32_t i = run.first; i < run.first + run.count; ++i) {
            const S24Rect &r = frame_.rects()[i];
            // A 64th of a texel on: a display pixel whose centre falls exactly on the edge between two native
            // pixels (every 15 of them at 1.875 times) then takes the right-hand one, as the CPU's floor()
            // does, rather than either by the interpolator's rounding.
            const float h = float(r.h) + 1.0f / 64.0f, v = float(r.v) + 1.0f / 64.0f;
            quad(float(r.x0), float(r.y0), float(r.x1), float(r.y1), (float(r.x0) + h) / 512.0f, v / 512.0f,
                 (float(r.x1) + h) / 512.0f, (v + float(r.y1 - r.y0)) / 512.0f);
        }
        s.run_count.push_back(uint32_t(st.size() / kVertexFloats) - s.run_first.back());
    }
    stats_.rects += unsigned(frame_.rects().size());
    const uint32_t words = uint32_t(std::min<size_t>(st.size(), size_t(kMaxVertices) * kVertexFloats));
    volatile uint32_t *out = s.vertices[c];
    for (uint32_t i = 0; i < words; ++i) { // GPU memory takes 32-bit stores
        uint32_t word;
        std::memcpy(&word, &st[i], 4);
        out[i] = word;
    }
    if (words) xsdk_gpu_invalidate(xsdk_gpu_address(out), words * 4);
    stats_.prepare_us += now_us() - t0;

    // Pen 0 over the screen, then the back layers.
    xsdk_gpu_set_shaders(&s.vertex, &s.pixel);
    xsdk_built_shader_set_literals(&blit_vert);
    xsdk_built_shader_set_literals(&system24_frag);
    xsdk_gpu_set_texture(SYSTEM24_FRAG_SAMPLER_0_1, &s.palette[c], &s.palette_sampler);
    xsdk_gpu_set_texture(SYSTEM24_FRAG_SAMPLER_0_0, &s.backdrop, &s.index_sampler);
    xsdk_gpu_set_vertices(0, xsdk_gpu_address(out), 6 * kVertexBytes);
    xsdk_gpu_draw(XSDK_PRIMITIVE_TRIANGLE_LIST, 6);
    draw_runs(false);
}

void System24Xenos::draw_front() {
    if (!s_) return;
    State &s = *s_;
    xsdk_gpu_set_shaders(&s.vertex, &s.pixel);
    xsdk_built_shader_set_literals(&blit_vert);
    xsdk_built_shader_set_literals(&system24_frag);
    xsdk_gpu_set_texture(SYSTEM24_FRAG_SAMPLER_0_1, &s.palette[s.copy], &s.palette_sampler);
    draw_runs(true);
}

void System24Xenos::draw_runs(bool front) {
    State &s = *s_;
    const uint32_t base = xsdk_gpu_address(s.vertices[s.copy]);
    const auto &runs = frame_.runs();
    for (size_t i = 0; i < runs.size() && i < s.run_first.size(); ++i) {
        const uint32_t first = s.run_first[i];
        if (first >= kMaxVertices) break;
        const uint32_t count = std::min(s.run_count[i], kMaxVertices - first) / 6 * 6;
        if (!count) continue;
        xsdk_gpu_set_texture(SYSTEM24_FRAG_SAMPLER_0_0, &s.textures[s.copy][uint32_t(runs[i].layer) + (front ? 4u : 0u)],
                             &s.index_sampler);
        for (uint32_t at = 0; at < count; at += 65532) { // a draw's most, whole triangles
            const uint32_t n = std::min(count - at, 65532u);
            xsdk_gpu_set_vertices(0, base + (first + at) * kVertexBytes, n * kVertexBytes);
            xsdk_gpu_draw(XSDK_PRIMITIVE_TRIANGLE_LIST, n);
        }
    }
}

} // namespace x360
