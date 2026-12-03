#include "gpu/model2_xenos.h"

// xsdk_add_shaders' header, named after the CMake target (CMakeLists.txt).
#ifndef DAYTONA_SHADERS_HEADER
#define DAYTONA_SHADERS_HEADER "default_shaders.h"
#endif
#include "xsdk/gpu.h"
#include "xsdk/log.h"
#include "xsdk/shader.h"
#include "xsdk/texture.h"
#include DAYTONA_SHADERS_HEADER

#include <chrono>
#include <cstring>
#include <vector>

namespace x360 {
namespace {

constexpr uint32_t kPoolBytes = 32u << 20;     // the sources' textures
constexpr uint32_t kVertexBytes = 4u << 20;    // a frame's vertices: 131072, about ten times a busy race frame's
constexpr uint32_t kBuffers = 2;               // palettes and vertices, taking turns
constexpr uint32_t kTextureAlign = 4096;       // xsdk_texture_attach
constexpr uint32_t kDrawVertices = 65535;      // a draw's most (a multiple of 3)
constexpr uint32_t kFenceTimeoutMs = 1000;

uint64_t now_us() {
    return uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(
                        std::chrono::steady_clock::now().time_since_epoch())
                        .count());
}

const XsdkVertexElement kLayout[] = {
    {XSDK_USAGE_POSITION, 0, XSDK_VERTEX_FLOAT4, 0, 0, {0, 0, 0, 0}, false},
    {XSDK_USAGE_TEXCOORD, 0, XSDK_VERTEX_FLOAT4, 0, 16, {0, 0, 0, 0}, false},
};
static_assert(sizeof(GpuVertex) == 32, "the layout's stride");

// Each program's pixel shader and its samplers' fetch constants (the index texture's, -1 for flat polygons).
struct Program {
    const XsdkBuiltShader *built;
    int index_slot, palette_slot;
};

const Program kPrograms[size_t(GpuProgram::Count)] = {
    {&model2_flat_frag, -1, MODEL2_FLAT_FRAG_SAMPLER_0_1},
    {&model2_flat_checker_frag, -1, MODEL2_FLAT_CHECKER_FRAG_SAMPLER_0_1},
    {&model2_model_frag, MODEL2_MODEL_FRAG_SAMPLER_0_0, MODEL2_MODEL_FRAG_SAMPLER_0_1},
    {&model2_alpha_frag, MODEL2_ALPHA_FRAG_SAMPLER_0_0, MODEL2_ALPHA_FRAG_SAMPLER_0_1},
    {&model2_checker_frag, MODEL2_CHECKER_FRAG_SAMPLER_0_0, MODEL2_CHECKER_FRAG_SAMPLER_0_1},
};

} // namespace

struct Model2Xenos::State {
    XsdkShader vertex{};
    XsdkShader pixel[size_t(GpuProgram::Count)]{};
    unsigned shaders_loaded = 0; // pixel shaders loaded, the vertex shader first
    bool vertex_loaded = false;
    XsdkSamplerState index_sampler[4]{}; // by mirror_u | mirror_v << 1
    XsdkSamplerState palette_sampler{};
    XsdkDepthStencilState depth_on{}, depth_off{};
    volatile uint32_t *pool = nullptr;
    uint32_t pool_used = 0;
    std::vector<XsdkTexture> textures; // by source id, while the pool holds them
    std::vector<uint8_t> uploaded;     // the same: 1 once its texture is in the pool
    XsdkTexture palette[kBuffers]{};
    bool palette_made[kBuffers]{};
    volatile uint32_t *vertices[kBuffers]{};
    uint32_t next = 0;

    // Lets the GPU finish everything queued, then empties the pool.
    void empty_pool() {
        xsdk_gpu_wait(xsdk_gpu_fence(), kFenceTimeoutMs);
        pool_used = 0;
        textures.clear();
        uploaded.clear();
    }
};

Model2Xenos::Model2Xenos() = default;
Model2Xenos::~Model2Xenos() { close(); }

bool Model2Xenos::is_open() const { return s_ != nullptr; }

bool Model2Xenos::open() {
    if (s_) return true;
    s_ = new State;
    State &s = *s_;
    auto fail = [&](const char *what, NTSTATUS status) {
        xsdk_log_write("gpu renderer: %s failed: 0x%08X", what, unsigned(status));
        close();
        return false;
    };
    NTSTATUS status = xsdk_shader_load(&s.vertex, model2_vert.container, model2_vert.container_bytes);
    if (!NT_SUCCESS(status)) return fail("loading model2.vert", status);
    s.vertex_loaded = true;
    const uint32_t stride = sizeof(GpuVertex);
    status = xsdk_shader_set_vertex_layout(&s.vertex, kLayout, sizeof kLayout / sizeof kLayout[0], &stride);
    if (!NT_SUCCESS(status)) return fail("the vertex layout", status);
    for (size_t i = 0; i < size_t(GpuProgram::Count); ++i) {
        status = xsdk_shader_load(&s.pixel[i], kPrograms[i].built->container, kPrograms[i].built->container_bytes);
        if (!NT_SUCCESS(status)) return fail("loading a pixel shader", status);
        ++s.shaders_loaded;
    }
    for (uint32_t m = 0; m < 4; ++m) {
        XsdkSampler sampler{};
        sampler.mag_filter = XSDK_FILTER_LINEAR;
        sampler.min_filter = XSDK_FILTER_LINEAR;
        sampler.mip_filter = XSDK_FILTER_LINEAR;
        sampler.address_u = (m & 1) ? XSDK_ADDRESS_MIRROR : XSDK_ADDRESS_WRAP;
        sampler.address_v = (m & 2) ? XSDK_ADDRESS_MIRROR : XSDK_ADDRESS_WRAP;
        sampler.address_w = XSDK_ADDRESS_WRAP;
        xsdk_texture_sampler_state(&s.index_sampler[m], &sampler);
    }
    XsdkSampler point{};
    point.mag_filter = point.min_filter = point.mip_filter = XSDK_FILTER_POINT;
    point.address_u = point.address_v = point.address_w = XSDK_ADDRESS_CLAMP;
    xsdk_texture_sampler_state(&s.palette_sampler, &point);
    XsdkDepthStencil depth{};
    depth.depth_test = true;
    depth.depth_write = true;
    depth.depth_compare = XSDK_COMPARE_GREATER_EQUAL; // one depth per polygon, larger in front (model2_frame.h)
    xsdk_gpu_depth_stencil_state(&s.depth_on, &depth);
    XsdkDepthStencil off{};
    off.depth_compare = XSDK_COMPARE_ALWAYS;
    xsdk_gpu_depth_stencil_state(&s.depth_off, &off);
    s.pool = xsdk_gpu_alloc(kPoolBytes);
    if (!s.pool) return fail("allocating the texture pool", 0);
    for (uint32_t b = 0; b < kBuffers; ++b) {
        s.vertices[b] = xsdk_gpu_alloc(kVertexBytes);
        if (!s.vertices[b]) return fail("allocating the vertices", 0);
        status = xsdk_texture_create(&s.palette[b], XSDK_FORMAT_A8R8G8B8, Model2Frame::kPaletteWidth,
                                     Model2Frame::kPaletteRows, 1, true);
        if (!NT_SUCCESS(status)) return fail("making the palette texture", status);
        s.palette_made[b] = true;
    }
    frame_.reset();
    xsdk_log_write("gpu renderer: open (%u MB of texture pool)", unsigned(kPoolBytes >> 20));
    return true;
}

void Model2Xenos::close() {
    if (!s_) return;
    State &s = *s_;
    xsdk_gpu_wait(xsdk_gpu_fence(), kFenceTimeoutMs); // nothing queued still reads what is freed below
    for (uint32_t b = 0; b < kBuffers; ++b) {
        if (s.palette_made[b]) xsdk_texture_free(&s.palette[b]);
        if (s.vertices[b]) xsdk_gpu_free(s.vertices[b]);
    }
    if (s.pool) xsdk_gpu_free(s.pool);
    for (unsigned i = 0; i < s.shaders_loaded; ++i) xsdk_shader_free(&s.pixel[i]);
    if (s.vertex_loaded) xsdk_shader_free(&s.vertex);
    delete s_;
    s_ = nullptr;
}

void Model2Xenos::reset() {
    frame_.reset();
    if (s_) s_->empty_pool();
}

void Model2Xenos::draw(const rt::Video &video) {
    if (!s_) return;
    State &s = *s_;
    const uint64_t t0 = now_us();
    frame_.build(video);
    const uint64_t t1 = now_us();
    stats_.build_us += t1 - t0;
    if (frame_.sources_reset() && !s.textures.empty()) {
        s.empty_pool(); // the frames still queued draw with the old textures
        ++stats_.pool_resets;
    }

    // The new sources' textures, each with its levels, at the pool's end.
    const size_t sources = frame_.source_count();
    s.textures.resize(sources);
    s.uploaded.resize(sources, 0);
    bool full = false;
    for (size_t id = 0; id < sources && !full; ++id) {
        if (s.uploaded[id]) continue;
        const GpuSource &src = frame_.source(int(id));
        XsdkTexture &texture = s.textures[id];
        if (!NT_SUCCESS(xsdk_texture_init(&texture, XSDK_FORMAT_R8G8, src.width, src.height, src.levels, true))) {
            xsdk_log_write("gpu renderer: no texture for a %ux%u source", unsigned(src.width), unsigned(src.height));
            s.uploaded[id] = 2; // never drawn
            continue;
        }
        const uint32_t at = (s.pool_used + kTextureAlign - 1) & ~(kTextureAlign - 1);
        if (at + texture.size_bytes > kPoolBytes) { full = true; break; }
        xsdk_texture_attach(&texture, s.pool + at / 4);
        for (uint32_t level = 0; level < src.levels; ++level)
            xsdk_texture_upload(&texture, level, &src.texels[src.level_offset(level)], src.level_width(level) * 2);
        xsdk_gpu_invalidate(texture.address, texture.size_bytes);
        s.pool_used = at + texture.size_bytes;
        s.uploaded[id] = 1;
        ++stats_.uploaded_sources;
    }
    if (full) // this frame draws what fits; the next makes every source again into an empty pool (below)
        xsdk_log_write("gpu renderer: the texture pool is full (%zu sources): starting it again", sources);

    // This frame's palettes and vertices, in the buffers the GPU is done with.
    const uint32_t b = s.next;
    s.next = (s.next + 1) % kBuffers;
    const uint32_t rows = frame_.palette_rows();
    if (rows) {
        xsdk_texture_upload_rows(&s.palette[b], 0, 0, rows, frame_.palette().data(), Model2Frame::kPaletteWidth * 4);
        xsdk_gpu_invalidate(s.palette[b].address, s.palette[b].size_bytes);
    }
    const auto &verts = frame_.vertices();
    const uint32_t capacity = kVertexBytes / sizeof(GpuVertex);
    const uint32_t count = uint32_t(std::min<size_t>(verts.size(), capacity));
    if (verts.size() > capacity) stats_.dropped_triangles += unsigned((verts.size() - capacity) / 3);
    {
        volatile uint32_t *out = s.vertices[b];
        const uint32_t words = count * (sizeof(GpuVertex) / 4);
        const auto *in = reinterpret_cast<const uint8_t *>(verts.data());
        for (uint32_t i = 0; i < words; ++i) { // GPU memory takes 32-bit stores
            uint32_t word;
            std::memcpy(&word, in + size_t(i) * 4, 4);
            out[i] = word;
        }
        if (words) xsdk_gpu_invalidate(xsdk_gpu_address(out), words * 4);
    }
    const uint32_t base = xsdk_gpu_address(s.vertices[b]);
    stats_.upload_us += now_us() - t1;

    xsdk_gpu_set_depth_stencil(&s.depth_on);
    int current = -1;
    for (const GpuBatch &batch : frame_.batches()) {
        if (batch.first >= count) break;
        if (batch.source >= 0 && (size_t(batch.source) >= sources || s.uploaded[size_t(batch.source)] != 1)) continue;
        const int program = int(batch.program);
        if (program != current) {
            xsdk_gpu_set_shaders(&s.vertex, &s.pixel[program]);
            xsdk_built_shader_set_literals(&model2_vert);
            xsdk_built_shader_set_literals(kPrograms[program].built);
            xsdk_gpu_set_texture(uint32_t(kPrograms[program].palette_slot), &s.palette[b], &s.palette_sampler);
            current = program;
        }
        if (batch.source >= 0) {
            const GpuSource &src = frame_.source(batch.source);
            xsdk_gpu_set_texture(uint32_t(kPrograms[program].index_slot), &s.textures[size_t(batch.source)],
                                 &s.index_sampler[(src.mirror_u ? 1 : 0) | (src.mirror_v ? 2 : 0)]);
        }
        const int x0 = std::max(batch.clip_x0, 0), y0 = std::max(batch.clip_y0, 0);
        const int x1 = std::min(batch.clip_x1, int(frame_.viewport().width));
        const int y1 = std::min(batch.clip_y1, int(frame_.viewport().height));
        if (x1 <= x0 || y1 <= y0) continue;
        xsdk_gpu_set_scissor(uint32_t(x0), uint32_t(y0), uint32_t(x1 - x0), uint32_t(y1 - y0));
        const uint32_t end = std::min(batch.first + batch.count, count);
        for (uint32_t first = batch.first; first + 3 <= end; first += kDrawVertices) {
            const uint32_t n = std::min(end - first, kDrawVertices) / 3 * 3;
            xsdk_gpu_set_vertices(0, base + first * uint32_t(sizeof(GpuVertex)), n * uint32_t(sizeof(GpuVertex)));
            xsdk_gpu_draw(XSDK_PRIMITIVE_TRIANGLE_LIST, n);
        }
    }
    // Dropped only now: the batches above read the sources' sampler modes (frame_.source).
    if (full) frame_.reset();
    // What follows (the front layer, the text) draws over everything, as before.
    xsdk_gpu_set_depth_stencil(&s.depth_off);
    xsdk_gpu_set_scissor(0, 0, uint32_t(frame_.viewport().width), uint32_t(frame_.viewport().height));
}

} // namespace x360
