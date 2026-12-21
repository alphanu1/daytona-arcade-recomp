#!/usr/bin/env python3
"""Derive the iOS GLES2 renderer (gpu_gl.cpp / gpu_gl.h) from the Vita vitaGL renderer.
usage: port_gpu_gl.py VITA_DIR OUT_DIR       Every patch asserts that it matched, so a changed upstream fails loudly."""
import re, sys
V, O = sys.argv[1], sys.argv[2]

def sub(s, old, new, count=1, regex=False):
    if regex:
        s2, n = re.subn(old, new, s, count=count, flags=re.S)
        assert n >= 1, 'no match for regex: ' + old[:70]
        return s2
    assert old in s, 'not found: ' + old[:80]
    return s.replace(old, new, count)

def cut_function(s, signature, replacement):
    i = s.index(signature)
    j = s.index('{', i)
    depth = 0
    k = j
    while True:
        if s[k] == '{': depth += 1
        elif s[k] == '}':
            depth -= 1
            if depth == 0: break
        k += 1
    return s[:i] + replacement + s[k + 1:]

# ------------------------------------------------------------------ header
h = open(V + '/gpu_gl.h').read()
h = sub(h, '''// vitaGL.h does not include the sceGxm headers it needs: they must come first.
#include <psp2/gxm.h>
#include <psp2/kernel/processmgr.h>
#include <vitaGL.h>
''', '''// iOS: OpenGL ES 2.0 (derived from the vitaGL renderer by tools/port_gpu_gl.py)
#if __has_include(<OpenGLES/ES2/gl.h>)
#include <OpenGLES/ES2/gl.h>
#include <OpenGLES/ES2/glext.h>
#else
#include <GLES2/gl2.h>
#endif
typedef int SceUID;
typedef unsigned int SceSize;
''')
h = sub(h, '    static int s24_thread_entry(SceSize args, void *argp);\n', '')
h = sub(h, 'bool gl_init();              // init vitaGL + shaders; false on failure (see gl_error())',
        '''bool gl_init();              // compile shaders, set state; the GL context must already exist
void gl_set_display(int w, int h); // call before gl_init(): drawable size in pixels
void gl_set_swap(void (*swap)());  // gl_end_frame() calls this to present (SDL_GL_SwapWindow)''')
open(O + '/gpu_gl.h', 'w').write(h)

# ------------------------------------------------------------------ source
c = open(V + '/gpu_gl.cpp').read()
c = sub(c, '#include <psp2/kernel/threadmgr.h>\n#include <psp2/power.h>\n', '#include <chrono>\n#include <cstdlib>\n#include <unordered_map>\n')
c = sub(c, '#define DAYTONA_GL_GPU_TIMING 1', '#define DAYTONA_GL_GPU_TIMING 0')
# display size becomes a run-time value
c = sub(c, '''constexpr float kDisplayW = 960.0f;
constexpr float kDisplayH = 544.0f;''', '''float kDisplayW = 1024.0f;   // iOS: the real drawable size, set by gl_set_display()
float kDisplayH = 768.0f;''')
c = sub(c, 'constexpr float kScale = kDisplayH / kSourceH;\nconstexpr float kOffsetX = (kDisplayW - kSourceW * kScale) * 0.5f;',
        'float kScale = kDisplayH / kSourceH;\nfloat kOffsetX = (kDisplayW - kSourceW * kScale) * 0.5f;')
# timer + gpu wait
c = sub(c, 'inline uint64_t now_us() { return sceKernelGetProcessTimeWide(); }',
 '''inline uint64_t now_us() {
    return uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(
                        std::chrono::steady_clock::now().time_since_epoch()).count());
}
void (*g_swap)() = nullptr;''')
c = sub(c, '''void wait_gpu() {
#if DAYTONA_GL_GPU_TIMING
    sceGxmFinish(gxm_context);
#else
    glFinish();
#endif
}''', '''void wait_gpu() { glFinish(); }

// ---- GLES2: vitaGL let the renderer write pixels straight into texture memory. Here each such
// texture keeps a CPU copy (RGBA, rows of `width` pixels) that is uploaded when it changed.
struct TexShadow { uint32_t w = 0, h = 0; std::vector<uint32_t> px; };
std::unordered_map<uint32_t, TexShadow> g_shadow;
std::unordered_map<uint32_t, std::pair<uint32_t, uint32_t>> g_tex_size;
void upload_rows(uint32_t texture, uint32_t y0, uint32_t y1) {
    auto it = g_shadow.find(texture);
    if (it == g_shadow.end()) return;
    TexShadow &s = it->second;
    y1 = std::min(y1, s.h);
    if (y0 >= y1) return;
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, GLint(y0), GLsizei(s.w), GLsizei(y1 - y0), GL_RGBA, GL_UNSIGNED_BYTE,
                    &s.px[size_t(y0) * s.w]);
}
void upload_all(uint32_t texture) { upload_rows(texture, 0, 0xffffffffu); }''')
# vertex memory: plain heap, plain VBO
c = sub(c, 'static_cast<Vertex *>(vglForceAlloc(uint32_t(cap * sizeof(Vertex))))', 'static_cast<Vertex *>(std::malloc(cap * sizeof(Vertex)))')
c = sub(c, 'if (data) vglFree(data); // the GPU is idle (gl_begin_frame) and the VBO is re-pointed in execute()', 'if (data) std::free(data);')
c = sub(c, 'if (data) vglFree(data);\n        data = nullptr;', 'if (data) std::free(data);\n        data = nullptr;')
c = sub(c, 'vglBufferData(GL_ARRAY_BUFFER, g.verts.data); // the VBO uses our GPU memory as is',
        'glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(g.verts.size * sizeof(Vertex)), g.verts.data, GL_STREAM_DRAW);')
# diagnostics that asked the Vita for clocks / VRAM
c = sub(c, 'scePowerGetArmClockFrequency(), scePowerGetGpuClockFrequency()', '0, 0')
c = sub(c, 'vglMemFree(VGL_MEM_VRAM) / 1024);\n    gl_log("%s", r.text.c_str());', '0u);\n    gl_log("%s", r.text.c_str());')
# init: the context is created by the frontend
c = sub(c, r'    vglSetupRuntimeShaderCompiler.*?    vglWaitVblankStart\(GL_TRUE\);\n', '', regex=True)
c = sub(c, 'bool gl_init() {\n    g.error[0] = 0;', '''void gl_set_display(int w, int h) {
    kDisplayW = float(w);
    kDisplayH = float(h);
    kScale = kDisplayH / kSourceH;
    kOffsetX = (kDisplayW - kSourceW * kScale) * 0.5f;
}
void gl_set_swap(void (*swap)()) { g_swap = swap; }

bool gl_init() {
    g.error[0] = 0;''')
c = sub(c, '#version 140\\n', '')                       # GLSL ES 1.00 needs no version line
c = sub(c, 'vglSwapBuffers(GL_FALSE);', 'if (g_swap) g_swap();')
c = sub(c, '        vglBufferData(GL_ARRAY_BUFFER, nullptr); // our memory: vitaGL must not free it\n', '')
# textures: remember sizes, hand out the CPU copy
c = sub(c, '''    glTexImage2D(GL_TEXTURE_2D, 0, GLint(format), GLsizei(w), GLsizei(h), 0, GLenum(format), GL_UNSIGNED_BYTE, pixels);
    return texture;''', '''    glTexImage2D(GL_TEXTURE_2D, 0, GLint(format), GLsizei(w), GLsizei(h), 0, GLenum(format), GL_UNSIGNED_BYTE, pixels);
    g_tex_size[texture] = {w, h};
    g_shadow.erase(texture);                       // an id may be reused after a delete
    return texture;''')
c = sub(c, '''    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    return vglGetTexDataPointer(GL_TEXTURE_2D);
}''', '''    TexShadow &s = g_shadow[texture];
    if (s.px.empty()) {
        const auto d = g_tex_size[texture];
        s.w = d.first; s.h = d.second;
        s.px.assign(size_t(s.w) * s.h, 0u);
    }
    return s.px.data();
}''')
# upload what the code above wrote into those copies
c = sub(c, '        out[k] = RGBA8(r, gg, b, 255);\n    }\n', '        out[k] = RGBA8(r, gg, b, 255);\n    }\n    upload_rows(palette_texture_, row, row + 1);\n')
c = sub(c, '        slot.palette_generation = video.system24_palette_generation();\n    }',
        '        slot.palette_generation = video.system24_palette_generation();\n        upload_all(slot.palette_texture);\n    }')
c = sub(c, '        slot.generation = video.system24_texture_generation();\n    }\n    slot.backdrop',
        '        slot.generation = video.system24_texture_generation();\n        if (slot.uploaded_tiles)\n            for (size_t i = 0; i < 8; ++i) upload_all(slot.textures[i]);\n    }\n    slot.backdrop')
c = sub(c, '    s24_stop_thread();\n    g.s24_palette_texture = 0;', '    s24_stop_thread();\n    g_shadow.clear();\n    g_tex_size.clear();\n    g.s24_palette_texture = 0;')
# no worker thread: the 2D layers are always prepared inline
c = cut_function(c, 'int GpuGlRenderer::s24_thread_entry(SceSize, void *argp)', '')
c = cut_function(c, 'bool GpuGlRenderer::s24_start_thread()', 'bool GpuGlRenderer::s24_start_thread() { s24_thread_ = -1; return false; }')
c = cut_function(c, 'void GpuGlRenderer::s24_stop_thread()', 'void GpuGlRenderer::s24_stop_thread() { s24_join(); }')
c = sub(c, '    sceKernelSignalSema(s24_start_, 1);\n', '')
c = sub(c, '    sceKernelWaitSema(s24_done_, 1, nullptr);\n', '')
open(O + '/gpu_gl.cpp', 'w').write(c)
left = [m for m in re.findall(r'\b(?:vgl[A-Za-z0-9_]*|sce[A-Z][A-Za-z0-9_]*|SCE_[A-Z0-9_]*|psp2)\b', c + h)]
print('patched. Vita-only tokens left:', sorted(set(left)) or 'none')
