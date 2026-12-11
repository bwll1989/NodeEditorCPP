// ============================================================================
//  BenchGpu.cpp —— GPU 渲染基准（display GL 合成链路对应项）
// ----------------------------------------------------------------------------
//  【与生产路径同源】复用 GlContextWGL（隐藏窗口 + 3.3 core 上下文，与
//  GlRenderer 同一套两步创建法）与 GlLoader 函数表；顶点/片元着色器、
//  顶点布局（5-float，attrib2 常量 1.0）、alpha 混合公式、压缩纹理路径
//  全部按 GlRenderer.cpp 逐字复刻——评分项即真实渲染负载。
//
//  【测试项】
//    G1 dxt_upload_1080p     DXT5 压缩纹理上传（HAP5 DXT 直传同款：
//                            glCompressedTexSubImage2D + glFinish 完成等待）
//    G2 rgba_upload_1080p    RGBA 纹理上传（软解路径同款 glTexSubImage2D）
//    G3 composite_1080p_x1   1080p 画布 1 层全屏合成（FBO+blend+采样）
//    G4 composite_1080p_x4   1080p 画布 4 层全屏合成
//    G5 composite_4k_x1      4K 画布 1 层
//    G6 composite_4k_x4      4K 画布 4 层
//
//  【口径说明】
//    * 上传测 glFinish 全链完成（提交→GPU 落盘），生产路径上传后立即
//      采样呈现、GPU 同样必须逐帧完成——此为保守下界；
//    * 合成测纯 GPU 采样+混合吞吐（纹理内容静态，上传另测）——对应
//      稳态播放的 GPU 负载主体；
//    * 不测 SwapBuffers（vsync 与物理屏刷新耦合会污染评分；呈现层病态
//      由 display 运行时自适应治理，非硬件能力项）。
// ============================================================================
#include "bench/BenchGpu.hpp"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <utility>
#include <vector>

#include "GlContextWGL.hpp"
#include "GlLoader.hpp"

namespace ms {
namespace gl {
// 命名空间别名（GlLoader 的函数表与常量都在 ms::gl）
}
}

namespace bench {
namespace {

namespace gl = ms::gl;  // 命名空间别名（函数表/常量直接以 gl:: 前缀引用）

using Clock = std::chrono::steady_clock;

// ---- 着色器（GlRenderer 的 kVertexShader/kFragmentShader 逐字复刻； ----
// ----      两处需同步维护——修改任一处须同步另一处）--------------------
constexpr char kVertSrc[] = R"(
#version 330 core
layout(location = 0) in vec2 a_pos;
layout(location = 1) in vec2 a_uv;
layout(location = 2) in float a_alpha;
layout(location = 3) in float a_q;
uniform vec2 u_outSize;
out vec2 v_uv;
out float v_alpha;
out float v_q;
void main() {
    vec2 ndc = a_pos / u_outSize * 2.0 - 1.0;
    gl_Position = vec4(ndc, 0.0, 1.0);
    v_uv = a_uv;
    v_alpha = a_alpha;
    v_q = a_q;
}
)";

constexpr char kFragSrc[] = R"(
#version 330 core
in vec2 v_uv;
in float v_alpha;
in float v_q;
uniform sampler2D u_tex;
uniform vec2 u_frameSize;
uniform float u_opacity;
uniform vec3 u_rgb_gain;
uniform float u_gamma;
out vec4 fragColor;
void main() {
    vec2 uv = v_uv / v_q;
    vec2 px = uv * u_frameSize;
    if (px.x < -0.5 || px.y < -0.5 ||
        px.x > u_frameSize.x + 0.5 || px.y > u_frameSize.y + 0.5)
        discard;
    vec4 c = texture(u_tex, uv);
    vec3 rgb = c.rgb * u_rgb_gain;
    if (abs(u_gamma - 1.0) > 1e-4)
        rgb = pow(clamp(rgb, 0.0, 1.0), vec3(1.0 / u_gamma));
    fragColor = vec4(rgb * v_alpha, c.a * u_opacity);
}
)";

bool compileShader(unsigned type, const char* src, unsigned& out) {
    out = gl::glCreateShader(type);
    gl::glShaderSource(out, 1, &src, nullptr);
    gl::glCompileShader(out);
    int ok = 0;
    gl::glGetShaderiv(out, gl::GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[1024] = "";
        gl::glGetShaderInfoLog(out, sizeof(log), nullptr, log);
        std::fprintf(stderr, "[bench-gpu] shader compile failed: %s\n", log);
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// GlBench —— 隐藏窗口 GL 环境（合成管线等价资源：程序/VAO/VBO/纹理/FBO）
// ---------------------------------------------------------------------------
struct GlBench {
    ms::GlContextWGL ctx;
    unsigned program  = 0;
    unsigned vao      = 0;
    unsigned vbo      = 0;
    unsigned tex_rgba = 0;  // 1080p RGBA 纹理（软解上传路径）
    unsigned tex_dxt  = 0;  // DXT5 压缩纹理（HAP 直传路径）
    unsigned fbo      = 0;  // 离屏合成 FBO（两段式渲染同款）
    unsigned fbo_tex  = 0;
    int      fbo_w    = 0;
    int      fbo_h    = 0;
    int loc_out_size = -1, loc_tex = -1, loc_frame_size = -1,
        loc_opacity = -1, loc_rgb_gain = -1, loc_gamma = -1;
    std::string err;

    bool init() {
        ms::GlContextWGL::WindowGeom geom;
        geom.hidden = true;  // 离屏测试：窗口不显示，渲染照常
        geom.w      = 64;
        geom.h      = 64;
        geom.title  = L"MergePlayerBench";
        if (!ctx.create(geom)) {
            err = "GL 上下文创建失败（驱动过旧/无桌面会话）";
            return false;
        }
        unsigned vs = 0, fs = 0;
        if (!compileShader(gl::GL_VERTEX_SHADER, kVertSrc, vs)) {
            err = "顶点着色器编译失败";
            return false;
        }
        if (!compileShader(gl::GL_FRAGMENT_SHADER, kFragSrc, fs)) {
            err = "片元着色器编译失败";
            return false;
        }
        program = gl::glCreateProgram();
        gl::glAttachShader(program, vs);
        gl::glAttachShader(program, fs);
        gl::glLinkProgram(program);
        gl::glDeleteShader(vs);
        gl::glDeleteShader(fs);
        int linked = 0;
        gl::glGetProgramiv(program, gl::GL_LINK_STATUS, &linked);
        if (!linked) {
            char log[1024] = "";
            gl::glGetProgramInfoLog(program, sizeof(log), nullptr, log);
            err = std::string("程序链接失败: ") + log;
            return false;
        }
        loc_out_size   = gl::glGetUniformLocation(program, "u_outSize");
        loc_tex        = gl::glGetUniformLocation(program, "u_tex");
        loc_frame_size = gl::glGetUniformLocation(program, "u_frameSize");
        loc_opacity    = gl::glGetUniformLocation(program, "u_opacity");
        loc_rgb_gain   = gl::glGetUniformLocation(program, "u_rgb_gain");
        loc_gamma      = gl::glGetUniformLocation(program, "u_gamma");

        gl::glGenVertexArrays(1, &vao);
        gl::glGenBuffers(1, &vbo);
        gl::glBindVertexArray(vao);
        gl::glBindBuffer(gl::GL_ARRAY_BUFFER, vbo);
        gl::glBufferData(gl::GL_ARRAY_BUFFER, 4 * 5 * sizeof(float), nullptr,
                         gl::GL_DYNAMIC_DRAW);
        gl::glBindVertexArray(0);

        // alpha 混合（与 GlRenderer::beginFrame 同款公式）
        gl::glEnable(gl::GL_BLEND);
        gl::glBlendFuncSeparate(gl::GL_SRC_ALPHA, gl::GL_ONE_MINUS_SRC_ALPHA,
                                gl::GL_ONE, gl::GL_ONE_MINUS_SRC_ALPHA);
        gl::glDisable(gl::GL_DEPTH_TEST);
        gl::glDisable(gl::GL_CULL_FACE);
        gl::glDisable(gl::GL_SCISSOR_TEST);
        gl::glDisable(gl::GL_STENCIL_TEST);
        return gl::glGetError() == gl::GL_NO_ERROR;
    }

    /// RGBA 纹理（w×h；伪随机内容——避免全零被驱动优化）
    bool ensureRgbaTex(int w, int h) {
        if (tex_rgba) gl::glDeleteTextures(1, &tex_rgba);
        gl::glGenTextures(1, &tex_rgba);
        gl::glBindTexture(gl::GL_TEXTURE_2D, tex_rgba);
        std::vector<std::uint8_t> px(static_cast<std::size_t>(w) * h * 4);
        for (std::size_t i = 0; i < px.size(); ++i)
            px[i] = static_cast<std::uint8_t>(i * 31 + (i >> 12));
        gl::glTexImage2D(gl::GL_TEXTURE_2D, 0, gl::GL_RGBA, w, h, 0,
                         gl::GL_RGBA, gl::GL_UNSIGNED_BYTE, px.data());
        gl::glTexParameteri(gl::GL_TEXTURE_2D, gl::GL_TEXTURE_MIN_FILTER,
                            gl::GL_LINEAR);
        gl::glTexParameteri(gl::GL_TEXTURE_2D, gl::GL_TEXTURE_MAG_FILTER,
                            gl::GL_LINEAR);
        gl::glTexParameteri(gl::GL_TEXTURE_2D, gl::GL_TEXTURE_WRAP_S,
                            gl::GL_CLAMP_TO_EDGE);
        gl::glTexParameteri(gl::GL_TEXTURE_2D, gl::GL_TEXTURE_WRAP_T,
                            gl::GL_CLAMP_TO_EDGE);
        return gl::glGetError() == gl::GL_NO_ERROR;
    }

    /// DXT5 压缩纹理（w×h；分配即带数据，逐帧 SubImage 覆盖）
    bool ensureDxtTex(int w, int h, unsigned fmt, const void* data,
                      unsigned bytes) {
        if (tex_dxt) gl::glDeleteTextures(1, &tex_dxt);
        gl::glGenTextures(1, &tex_dxt);
        gl::glBindTexture(gl::GL_TEXTURE_2D, tex_dxt);
        gl::glCompressedTexImage2D(gl::GL_TEXTURE_2D, 0, fmt, w, h, 0,
                                   static_cast<int>(bytes), data);
        gl::glTexParameteri(gl::GL_TEXTURE_2D, gl::GL_TEXTURE_MIN_FILTER,
                            gl::GL_LINEAR);
        gl::glTexParameteri(gl::GL_TEXTURE_2D, gl::GL_TEXTURE_MAG_FILTER,
                            gl::GL_LINEAR);
        gl::glTexParameteri(gl::GL_TEXTURE_2D, gl::GL_TEXTURE_WRAP_S,
                            gl::GL_CLAMP_TO_EDGE);
        gl::glTexParameteri(gl::GL_TEXTURE_2D, gl::GL_TEXTURE_WRAP_T,
                            gl::GL_CLAMP_TO_EDGE);
        return gl::glGetError() == gl::GL_NO_ERROR;
    }

    /// 离屏 FBO（画布尺寸；两段式渲染的离屏合成段同款）
    bool ensureFbo(int w, int h) {
        if (fbo && fbo_w == w && fbo_h == h) return true;
        if (fbo)     gl::glDeleteFramebuffers(1, &fbo);
        if (fbo_tex) gl::glDeleteTextures(1, &fbo_tex);
        fbo_w = w;
        fbo_h = h;
        gl::glGenTextures(1, &fbo_tex);
        gl::glBindTexture(gl::GL_TEXTURE_2D, fbo_tex);
        gl::glTexImage2D(gl::GL_TEXTURE_2D, 0, gl::GL_RGBA, w, h, 0,
                         gl::GL_RGBA, gl::GL_UNSIGNED_BYTE, nullptr);
        gl::glGenFramebuffers(1, &fbo);
        gl::glBindFramebuffer(gl::GL_FRAMEBUFFER, fbo);
        gl::glFramebufferTexture2D(gl::GL_FRAMEBUFFER,
                                   gl::GL_COLOR_ATTACHMENT0,
                                   gl::GL_TEXTURE_2D, fbo_tex, 0);
        const unsigned st = gl::glCheckFramebufferStatus(gl::GL_FRAMEBUFFER);
        gl::glBindFramebuffer(gl::GL_FRAMEBUFFER, 0);
        return st == gl::GL_FRAMEBUFFER_COMPLETE;
    }

    /// 全屏 quad 顶点（画布像素坐标 + y 翻转；左上→左下→右上→右下 条带序）
    void fillQuad(std::vector<float>& verts, int w, int h) const {
        const float v[4][5] = {
            {0.0f, static_cast<float>(h), 0.0f, 0.0f, 1.0f},  // 左上（v=0=画面顶）
            {0.0f, 0.0f, 0.0f, 1.0f, 1.0f},                   // 左下
            {static_cast<float>(w), static_cast<float>(h), 1.0f, 0.0f,
             1.0f},                                           // 右上
            {static_cast<float>(w), 0.0f, 1.0f, 1.0f, 1.0f},  // 右下
        };
        static_assert(sizeof(v) == 4 * 5 * sizeof(float), "quad layout");
        std::memcpy(verts.data(), v, sizeof(v));
    }

    /// 绘制一次全屏 quad（attrib 每帧幂等重配——GlRenderer::drawQuad
    /// 同款防御：attrib2 disable + 常量 1.0，防状态残留黑屏）
    void drawQuad(const std::vector<float>& verts, int w, int h) {
        gl::glBindVertexArray(vao);
        gl::glBindBuffer(gl::GL_ARRAY_BUFFER, vbo);
        gl::glEnableVertexAttribArray(0);
        gl::glVertexAttribPointer(0, 2, gl::GL_FLOAT, gl::GL_FALSE,
                                  5 * sizeof(float),
                                  reinterpret_cast<const void*>(0));
        gl::glEnableVertexAttribArray(1);
        gl::glVertexAttribPointer(1, 2, gl::GL_FLOAT, gl::GL_FALSE,
                                  5 * sizeof(float),
                                  reinterpret_cast<const void*>(8));
        gl::glEnableVertexAttribArray(3);
        gl::glVertexAttribPointer(3, 1, gl::GL_FLOAT, gl::GL_FALSE,
                                  5 * sizeof(float),
                                  reinterpret_cast<const void*>(16));
        gl::glDisableVertexAttribArray(2);
        gl::glVertexAttrib1f(2, 1.0f);
        gl::glBufferData(gl::GL_ARRAY_BUFFER,
                         static_cast<std::ptrdiff_t>(verts.size() *
                                                     sizeof(float)),
                         verts.data(), gl::GL_DYNAMIC_DRAW);
        gl::glViewport(0, 0, w, h);
        gl::glDrawArrays(gl::GL_TRIANGLE_STRIP, 0, 4);
    }
};

/// 定长时间片测量（预热 20 次后计时——与 CPU 组同口径）
template <typename Once>
double loopFps(double seconds, Once&& once) {
    for (int i = 0; i < 20; ++i)
        if (!once()) return -1.0;
    double       acc = 0.0;
    std::int64_t n   = 0;
    while (acc < seconds) {
        const Clock::time_point s = Clock::now();
        if (!once()) return -1.0;
        acc += std::chrono::duration<double>(Clock::now() - s).count();
        ++n;
    }
    return static_cast<double>(n) / (acc > 1e-9 ? acc : 1e-9);
}

// ---------------------------------------------------------------------------
// uploadDxtFps —— DXT 压缩纹理逐帧上传（HAP5 DXT 直传路径同款调用 +
// glFinish 完成等待——生产路径上传后立即采样呈现，此为保守下界）
// ---------------------------------------------------------------------------
double uploadDxtFps(GlBench& g, int w, int h, unsigned fmt,
                    const std::uint8_t* data, unsigned bytes,
                    double seconds) {
    if (!g.ensureDxtTex(w, h, fmt, data, bytes)) return -1.0;
    gl::glBindTexture(gl::GL_TEXTURE_2D, 0);
    const double fps = loopFps(seconds, [&]() -> bool {
        gl::glBindTexture(gl::GL_TEXTURE_2D, g.tex_dxt);
        gl::glCompressedTexSubImage2D(gl::GL_TEXTURE_2D, 0, 0, 0, w, h, fmt,
                                      static_cast<int>(bytes), data);
        gl::glFinish();
        return gl::glGetError() == gl::GL_NO_ERROR;
    });
    gl::glBindTexture(gl::GL_TEXTURE_2D, 0);
    return fps;
}

// ---------------------------------------------------------------------------
// uploadRgbaFps —— RGBA 纹理逐帧上传（软解路径同款调用）
// ---------------------------------------------------------------------------
double uploadRgbaFps(GlBench& g, int w, int h, const std::uint8_t* data,
                     double seconds) {
    if (!g.ensureRgbaTex(w, h)) return -1.0;
    gl::glPixelStorei(gl::GL_UNPACK_ROW_LENGTH, 0);
    gl::glPixelStorei(gl::GL_UNPACK_ALIGNMENT, 1);
    const double fps = loopFps(seconds, [&]() -> bool {
        gl::glBindTexture(gl::GL_TEXTURE_2D, g.tex_rgba);
        gl::glTexSubImage2D(gl::GL_TEXTURE_2D, 0, 0, 0, w, h, gl::GL_RGBA,
                            gl::GL_UNSIGNED_BYTE, data);
        gl::glFinish();
        return gl::glGetError() == gl::GL_NO_ERROR;
    });
    gl::glBindTexture(gl::GL_TEXTURE_2D, 0);
    return fps;
}

// ---------------------------------------------------------------------------
// compositeFps —— 离屏画布 N 层全屏合成（FBO + blend + 逐层 uniform 微变
// 防驱动合并优化；纹理内容静态——上传吞吐另测，此项测纯 GPU 采样/混合）。
// 返回 fps + 帧生成稳定性逐帧分布（多路同步核心指标——合成是出帧链末端，
// 驱动调度抖动/显存回收尖峰都直接体现为最坏帧变差；预算 = 16.7ms@60fps
// 硬实时线）
// ---------------------------------------------------------------------------
std::pair<double, bench::FrameStability> compositeFps(GlBench& g, int canvas_w,
                                                      int canvas_h, int layers,
                                                      unsigned tex,
                                                      double seconds) {
    if (!g.ensureFbo(canvas_w, canvas_h)) return {-1.0, bench::FrameStability{}};

    std::vector<float> verts(4 * 5);
    g.fillQuad(verts, canvas_w, canvas_h);

    gl::glUseProgram(g.program);
    gl::glUniform2f(g.loc_out_size, static_cast<float>(canvas_w),
                    static_cast<float>(canvas_h));
    gl::glUniform2f(g.loc_frame_size, static_cast<float>(canvas_w),
                    static_cast<float>(canvas_h));
    gl::glUniform3f(g.loc_rgb_gain, 1.0f, 1.0f, 1.0f);
    gl::glUniform1f(g.loc_gamma, 1.0f);
    gl::glUniform1i(g.loc_tex, 0);
    gl::glActiveTexture(gl::GL_TEXTURE0);

    float       opac = 0.95f;  // 逐帧微变——防相同 uniform 合并
    const float opacity_step = 0.0007f;

    gl::glBindFramebuffer(gl::GL_FRAMEBUFFER, g.fbo);
    for (int i = 0; i < 20; ++i) {  // 预热（不计入）
        gl::glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
        gl::glClear(gl::GL_COLOR_BUFFER_BIT);
        gl::glBindTexture(gl::GL_TEXTURE_2D, tex);
        gl::glEnable(gl::GL_BLEND);
        for (int l = 0; l < layers; ++l) {
            opac += opacity_step;
            if (opac > 1.0f) opac = 0.9f;
            gl::glUniform1f(g.loc_opacity, opac);
            g.drawQuad(verts, canvas_w, canvas_h);
        }
        gl::glFinish();
        if (gl::glGetError() != gl::GL_NO_ERROR)
            return {-1.0, bench::FrameStability{}};
    }
    std::vector<double> ms;
    double              acc = 0.0;
    while (acc < seconds) {
        const Clock::time_point t0 = Clock::now();
        gl::glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
        gl::glClear(gl::GL_COLOR_BUFFER_BIT);
        gl::glBindTexture(gl::GL_TEXTURE_2D, tex);
        gl::glEnable(gl::GL_BLEND);
        for (int l = 0; l < layers; ++l) {
            opac += opacity_step;
            if (opac > 1.0f) opac = 0.9f;
            gl::glUniform1f(g.loc_opacity, opac);
            g.drawQuad(verts, canvas_w, canvas_h);
        }
        gl::glFinish();
        if (gl::glGetError() != gl::GL_NO_ERROR)
            return {-1.0, bench::FrameStability{}};
        const double d = std::chrono::duration<double, std::milli>(
                             Clock::now() - t0).count();
        ms.push_back(d);
        acc += d / 1000.0;
    }
    gl::glBindFramebuffer(gl::GL_FRAMEBUFFER, 0);
    const double fps = static_cast<double>(ms.size()) /
                       (acc > 1e-9 ? acc : 1e-9);
    // 帧预算 = 1000/60fps（硬实时线，未含余量）
    return {fps, stabilityFromSamples(ms, 16.67)};
}

} // namespace

// ---------------------------------------------------------------------------
// runGpuTests —— GPU 测试组 + 评分（追加进 report.gpu_tests）
//   达标需求（已含 30% 运行余量）：
//     上传/合成 60fps 实时 → 78fps；4K 合成同理
// ---------------------------------------------------------------------------
void runGpuTests(Report& report, double seconds_per_test) {
    GlBench g;
    if (!g.init()) {
        TestResult t;
        t.id   = "gl_init";
        t.name = "GL 上下文初始化";
        t.ok   = false;
        t.note = g.err;
        report.gpu_tests.push_back(t);
        report.gl_ok = false;
        return;
    }
    report.gl_ok      = true;
    report.gpu_name   = reinterpret_cast<const char*>(
        gl::glGetString(gl::GL_RENDERER));
    report.gl_version = reinterpret_cast<const char*>(
        gl::glGetString(gl::GL_VERSION));
    report.gpu_vendor = reinterpret_cast<const char*>(
        gl::glGetString(gl::GL_VENDOR));

    // 1080p DXT5 载荷（Hap5 帧解码产物形态：480×270 块 ×16B）
    constexpr int kW = 1920, kH = 1080;
    constexpr unsigned kDxtBytes = kW / 4 * kH / 4 * 16;
    std::vector<std::uint8_t> dxt(kDxtBytes);
    for (std::size_t i = 0; i < dxt.size(); ++i)
        dxt[i] = static_cast<std::uint8_t>(i * 17 + (i >> 11));
    constexpr unsigned kDxtFmt = gl::GL_COMPRESSED_RGBA_S3TC_DXT5;

    std::vector<std::uint8_t> rgba(static_cast<std::size_t>(kW) * kH * 4);
    for (std::size_t i = 0; i < rgba.size(); ++i)
        rgba[i] = static_cast<std::uint8_t>(i * 13 + (i >> 10));

    // S3TC 支持探测（GlRenderer 同款判据：上传后查 INVALID_ENUM）
    {
        gl::glBindTexture(gl::GL_TEXTURE_2D, 0);
        unsigned probe = 0;
        gl::glGenTextures(1, &probe);
        gl::glBindTexture(gl::GL_TEXTURE_2D, probe);
        gl::glCompressedTexImage2D(gl::GL_TEXTURE_2D, 0, kDxtFmt, 4, 4, 0, 16,
                                   dxt.data());
        const unsigned e = gl::glGetError();
        gl::glDeleteTextures(1, &probe);
        if (e == gl::GL_INVALID_ENUM) {
            TestResult t;
            t.id   = "s3tc_support";
            t.name = "S3TC 压缩纹理支持";
            t.ok   = false;
            t.note = "驱动不支持 S3TC——HAP DXT 直传不可用（全部回退 RGBA）";
            report.gpu_tests.push_back(t);
            // 无 S3TC：跳过 DXT 上传项（RGBA 项照测），合成项用 RGBA 纹理
        }
    }

    const bool s3tc_ok = [&]() {
        for (const auto& t : report.gpu_tests)
            if (t.id == "s3tc_support") return false;
        return true;
    }();

    // ---- G1: DXT5 1080p 上传（HAP5 直传路径）--------------------------------
    if (s3tc_ok) {
        TestResult t;
        t.id   = "dxt_upload_1080p";
        t.name = "DXT5 压缩纹理上传 1080p";
        const double fps = uploadDxtFps(g, kW, kH, kDxtFmt, dxt.data(),
                                        kDxtBytes, seconds_per_test);
        if (fps > 0) {
            t.fps      = fps;
            t.ms_frame = 1000.0 / fps;
            t.scoreByFps(78.0);   // 60fps 实时 + 30% 余量
        } else {
            t.ok   = false;
            t.note = "压缩纹理上传失败";
        }
        report.gpu_tests.push_back(t);
    }

    // ---- G2: RGBA 1080p 上传（软解路径）-------------------------------------
    {
        TestResult t;
        t.id   = "rgba_upload_1080p";
        t.name = "RGBA 纹理上传 1080p";
        const double fps = uploadRgbaFps(g, kW, kH, rgba.data(),
                                         seconds_per_test);
        if (fps > 0) {
            t.fps      = fps;
            t.ms_frame = 1000.0 / fps;
            t.scoreByFps(78.0);
        } else {
            t.ok   = false;
            t.note = "纹理上传失败";
        }
        report.gpu_tests.push_back(t);
    }

    // ---- G3-G6: 离屏合成（1080p/4K × 1/4 层；DXT5 缺失时用 RGBA 纹理）------
    if (!g.ensureRgbaTex(kW, kH)) {
        TestResult t;
        t.id   = "composite_1080p_x4";
        t.name = "1080p 4 层合成";
        t.ok   = false;
        t.note = "纹理创建失败";
        report.gpu_tests.push_back(t);
        return;
    }
    const unsigned sample_tex = s3tc_ok ? g.tex_dxt : g.tex_rgba;
    if (s3tc_ok) {
        // DXT5 纹理已存在（上传测试创建）——重新绑定为可采样状态
        gl::glBindTexture(gl::GL_TEXTURE_2D, g.tex_dxt);
        gl::glTexParameteri(gl::GL_TEXTURE_2D, gl::GL_TEXTURE_MIN_FILTER,
                            gl::GL_LINEAR);
        gl::glBindTexture(gl::GL_TEXTURE_2D, 0);
    }

    struct CompCase {
        const char* id;
        const char* name;
        int         w, h, layers;
    };
    const CompCase cases[] = {
        {"composite_1080p_x1", "1080p 1 层合成", kW, kH, 1},
        {"composite_1080p_x4", "1080p 4 层合成", kW, kH, 4},
        {"composite_4k_x1",    "4K 1 层合成",    kW * 2, kH * 2, 1},
        {"composite_4k_x4",    "4K 4 层合成",    kW * 2, kH * 2, 4},
    };
    for (const auto& c : cases) {
        TestResult t;
        t.id   = c.id;
        t.name = c.name;
        const auto [fps, st] = compositeFps(g, c.w, c.h, c.layers,
                                            sample_tex, seconds_per_test);
        if (fps > 0) {
            t.fps       = fps;
            t.ms_frame  = 1000.0 / fps;
            t.stability = st;
            t.scoreByFps(78.0);
        } else {
            t.ok   = false;
            t.note = "合成渲染失败";
        }
        report.gpu_tests.push_back(t);
    }
}

} // namespace bench
