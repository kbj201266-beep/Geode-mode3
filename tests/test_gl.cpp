// 안 보이는 쿼드를 빼고, 바뀐 것만 보내서 그린 화면이 원본과 픽셀까지 같은지 실제 OpenGL ES 2로 비교한다.
// g++ -std=c++23 -O2 tests/test_gl.cpp -lEGL -lGLESv2 && EGL_PLATFORM=surfaceless ./a.out
#include <EGL/egl.h>
#include <GLES2/gl2.h>

#include "../src/AtlasUploader.hpp"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <random>
#include <vector>

using namespace gro::cull;
static constexpr int W = 960, H = 540;

static void require(bool ok, char const* what) {
    if (ok) return;
    std::printf("FAIL %s (gl 0x%x, egl 0x%x)\n", what, glGetError(), eglGetError());
    std::exit(1);
}
static GLuint shader(GLenum type, char const* text) {
    auto s = glCreateShader(type);
    glShaderSource(s, 1, &text, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    require(ok, "셰이더");
    return s;
}
static double ms(auto from) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count();
}

// cocos2d-x의 CCTextureAtlas가 버퍼를 다루는 방식 (VAO를 쓰지 않는 경우)
struct Atlas {
    std::vector<Quad> quads;
    std::vector<std::uint16_t> indices;
    GLuint buffers[2] {};
    std::size_t total = 0;
    bool dirty = false;
    mutable std::vector<Quad> sent; // 원본 방식일 때 버퍼에 들어 있는 내용

    explicit Atlas(std::size_t capacity) {
        glGenBuffers(2, buffers);
        resize(capacity);
    }
    ~Atlas() { glDeleteBuffers(2, buffers); }
    Atlas(Atlas const&) = delete;

    void resize(std::size_t capacity) {
        quads.resize(capacity);
        total = std::min(total, capacity);
        indices.clear();
        for (std::size_t i = 0; i < capacity; ++i) for (int k : { 0, 1, 2, 3, 2, 1 }) indices.push_back(std::uint16_t(i * 4 + k));
        mapBuffers();
        dirty = true;
    }
    void recreate() { // 앱으로 돌아왔을 때
        glDeleteBuffers(2, buffers);
        glGenBuffers(2, buffers);
        mapBuffers();
        dirty = true;
    }
    // 다시 보내지 않고도 그릴 수 있는 쿼드 수
    std::size_t drawable() const {
        auto n = total;
        while (n < quads.size() && !std::memcmp(&sent[n], &quads[n], sizeof(Quad))) ++n;
        return n;
    }
    void mapBuffers() const {
        sent = quads;
        glBindBuffer(GL_ARRAY_BUFFER, buffers[0]);
        glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(quads.size() * sizeof(Quad)), quads.data(), GL_DYNAMIC_DRAW);
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, buffers[1]);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, GLsizeiptr(indices.size() * 2), indices.data(), GL_STATIC_DRAW);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    }
    void draw(std::size_t n, std::size_t start) {
        if (!n) return;
        glBindBuffer(GL_ARRAY_BUFFER, buffers[0]);
        if (dirty) {
            glBufferSubData(GL_ARRAY_BUFFER, GLintptr(sizeof(Quad) * start), GLsizeiptr(sizeof(Quad) * n), &quads[start]);
            std::copy_n(quads.begin() + std::ptrdiff_t(start), n, sent.begin() + std::ptrdiff_t(start));
            dirty = false;
        }
        glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(Vertex), reinterpret_cast<void*>(offsetof(Vertex, x)));
        glVertexAttribPointer(1, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(Vertex), reinterpret_cast<void*>(offsetof(Vertex, r)));
        glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, sizeof(Vertex), reinterpret_cast<void*>(offsetof(Vertex, u)));
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, buffers[1]);
        glDrawElements(GL_TRIANGLES, GLsizei(n * 6), GL_UNSIGNED_SHORT, reinterpret_cast<void*>(start * 12));
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    }
};

// 게임이 할 법한 일을 무작위로 섞어 가며, 같은 일을 한 두 아틀라스를 원본 방식과 최적화 방식으로 그려 비교한다.
static void fuzzUploads(GLuint program, std::mt19937& rng, int steps) {
    static constexpr int w = 256, h = 144;
    auto rnd = [&](float a, float b) { return a + (b - a) * float(rng() % 100001) / 100000.f; };
    auto chance = [&](unsigned percent) { return rng() % 100 < percent; };
    auto randomQuad = [&](float hidden) {
        float cx = rnd(0, w), cy = rnd(0, h), s = rnd(1, 9);
        if (rnd(0, 1) < hidden) rng() % 2 ? s = 0 : cx += 2 * w; // 숨기거나 화면 밖으로
        Quad q;
        std::uint8_t alpha = std::uint8_t(64 + rng() % 192), c = std::uint8_t(rng() % (alpha + 1));
        if (rng() % 4 == 0) alpha = c = 0;
        for (int k = 0; k < 4; ++k) {
            q.v[k] = { cx + (k & 2 ? s : -s), cy + (k & 1 ? -s : s), 0, c, std::uint8_t(c / 2), c, alpha, float(k >> 1), float(k & 1) };
        }
        return q;
    };

    gro::AtlasUploader uploader;
    uploader.retryAfter = 6; // 짧은 시험에서도 모든 상태를 자주 오가게 한다
    struct Pair {
        std::unique_ptr<Atlas> original, optimized;
        gro::AtlasUploader::State state; // 게임에서는 아틀라스 주소로 찾는다. 아틀라스가 지워져도 남아 있다.
        float hidden = 0;
        std::vector<Quad> before; // 깜빡이는 효과: 예전 모습으로 되돌아갈 때 쓴다
        std::size_t beforeTotal = 0;
    };
    std::vector<Pair> pairs(6);
    auto renew = [&](Pair& p, bool sameContent) {
        std::size_t capacity = 80 + rng() % 400;
        auto old = sameContent && p.original ? p.original->quads : std::vector<Quad> {};
        auto total = sameContent && p.original ? p.original->total : 0;
        if (!old.empty()) capacity = old.size();
        p.original.reset(); // 먼저 지워야 같은 버퍼 번호가 다시 나온다
        p.optimized.reset();
        for (auto* a : { &p.original, &p.optimized }) {
            *a = std::make_unique<Atlas>(capacity);
            if (!old.empty()) {
                (*a)->quads = old;
                (*a)->total = total;
            }
            (*a)->dirty = true;
        }
    };
    for (auto& p : pairs) renew(p, false);

    // 소프트웨어 렌더러는 앞의 쿼드가 빠지기만 해도 텍스처 좌표 보간이 1~2/255 달라진다(원본 방식끼리 비교해도 그렇다).
    // 단색 텍스처를 쓰면 그 차이가 사라져 완전히 같은지 비교할 수 있다.
    GLuint white = 0;
    glGenTextures(1, &white);
    glBindTexture(GL_TEXTURE_2D, white);
    std::uint8_t const texel[] = { 255, 255, 255, 255 };
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, texel);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);

    std::vector<std::uint8_t> a(w * h * 4), b(w * h * 4);
    float tx = 0;
    std::size_t skippedDraws = 0, skippedSmall = 0;
    for (int step = 0; step < steps; ++step) {
        if (chance(50)) tx = rnd(-60, 60) - (chance(15) ? 2 * w : 0); // 카메라가 움직이거나 멀리 이동함
        float mvp[16] = { 2.f / w, 0, 0, 0, 0, 2.f / h, 0, 0, 0, 0, 0, 0, tx * 2 / w - 1, -1, 0, 1 };
        glUniformMatrix4fv(glGetUniformLocation(program, "u_mvp"), 1, GL_FALSE, mvp);
        Frustum frustum(mvp);
        uploader.budget = chance(80) ? 1 << 20 : rng() % 60000;

        for (auto& p : pairs) {
            auto both = [&](auto const& change) {
                change(*p.original);
                change(*p.optimized);
            };
            unsigned what = rng() % 100;
            if (what < 1) renew(p, false);
            else if (what < 3) renew(p, true); // 같은 레벨에 다시 들어옴
            else if (what < 5) both([&, c = p.original->quads.size() + 1 + rng() % 100](Atlas& x) { x.resize(c); });
            else if (what < 7) both([](Atlas& x) { x.recreate(); });
            else if (what < 10) p.hidden = chance(50) ? 0 : rnd(0, 1.2f);
            else if (what < 13) {
                p.before = p.original->quads;
                p.beforeTotal = p.original->total;
            }
            else if (what < 23 && p.before.size() == p.original->quads.size()) both([&](Atlas& x) {
                x.quads = p.before;
                x.total = p.beforeTotal;
                x.dirty = true;
            });
            if (chance(8)) { // 스프라이트 추가/제거
                auto total = chance(30) ? rng() % 70 : rng() % (p.original->quads.size() + 1);
                std::vector<Quad> fresh;
                for (std::size_t i = p.original->total; i < total; ++i) fresh.push_back(randomQuad(p.hidden));
                bool quiet = total <= p.original->total && chance(50); // 줄어들기만 하면 보낼 것이 없다
                both([&](Atlas& x) {
                    std::copy(fresh.begin(), fresh.end(), x.quads.begin() + std::ptrdiff_t(std::min(x.total, total)));
                    x.total = total;
                    x.dirty |= !quiet;
                });
            }
            else if (chance(8)) { // 숨겼던 스프라이트를 내용 변경 없이 다시 그림
                auto total = p.original->total + rng() % (p.original->drawable() - p.original->total + 1);
                both([&](Atlas& x) { x.total = total; });
            }
            // 어떤 묶음은 매번, 어떤 묶음은 가끔 바뀐다. 값이 같은데 바뀌었다고 표시하는 일도 있다.
            bool busy = (&p - pairs.data()) % 2 ? (step / 40) % 2 : chance(10);
            if (busy && p.original->total) {
                for (std::size_t k = 0; k < 1 + rng() % 40; ++k) {
                    auto i = rng() % p.original->total;
                    auto q = randomQuad(p.hidden);
                    both([&](Atlas& x) { x.quads[i] = q; x.dirty = true; });
                }
            }
            else if (chance(40)) both([](Atlas& x) { x.dirty = true; });
        }

        bool cullable = chance(85), partial = chance(5);
        gro::DrawOptions options { cullable ? &frustum : nullptr, Blend::Premultiplied, chance(90), chance(50) };
        glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        glClearColor(0.3f, 0.5f, 0.7f, 1);

        std::vector<std::pair<std::size_t, std::size_t>> ranges;
        for (auto& p : pairs) {
            std::size_t start = partial && p.original->total > 10 ? rng() % 10 : 0;
            ranges.emplace_back(p.original->total - start, start);
        }
        glClear(GL_COLOR_BUFFER_BIT);
        for (std::size_t i = 0; i < pairs.size(); ++i) pairs[i].original->draw(ranges[i].first, ranges[i].second);
        glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, a.data());

        glClear(GL_COLOR_BUFFER_BIT);
        for (std::size_t i = 0; i < pairs.size(); ++i) {
            auto& x = *pairs[i].optimized;
            auto [n, start] = ranges[i];
            if (!n) continue;
            gro::AtlasView view { x.quads.data(), x.indices.data(), x.buffers[0], x.buffers[1], x.total, x.quads.size(), x.dirty };
            if (n < uploader.kMinQuads && uploader.allHidden(view, n, start, options)) {
                ++skippedSmall;
                continue;
            }
            if (chance(2)) uploader.restore(pairs[i].state, view); // 최적화를 끈 채로 그림
            else {
                auto plan = uploader.prepare(pairs[i].state, view, n, start, options);
                n = plan.count;
                start = plan.start;
                skippedDraws += n == 0;
            }
            x.dirty = view.dirty;
            x.draw(n, start);
            if (chance(1)) pairs[i].state.freeCopy();
        }
        // 일부만 그리면 원본은 그 부분만 보내고 "다 보냈다"고 표시한다. 게임은 항상 전부 그리므로 그런 낡은 상태는 남기지 않는다.
        if (partial) for (auto& p : pairs) p.original->dirty = p.optimized->dirty = true;
        glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, b.data());
        if (a != b) {
            std::printf("FAIL %d번째 단계에서 화면이 원본과 다름\n", step);
            std::exit(1);
        }
        require(glGetError() == GL_NO_ERROR, "GL 오류 없음");
    }
    auto const& s = uploader.saved;
    require(s.hidden && s.unchangedBytes && skippedDraws && skippedSmall, "모든 경로를 지남");
    std::printf("ok   무작위 단계 %d개 픽셀 일치 | 뺀 쿼드 %.0f%% | 보낸 양 %.1f MB, 그대로라 안 보낸 양 %.1f MB\n",
        steps, 100.0 * double(s.hidden) / double(s.quads), double(s.sentBytes) / 1e6, double(s.unchangedBytes) / 1e6);
}

int main(int argc, char** argv) {
    auto display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    require(eglInitialize(display, nullptr, nullptr), "EGL");
    eglBindAPI(EGL_OPENGL_ES_API);
    EGLint const configAttr[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_NONE };
    EGLConfig config;
    EGLint found = 0;
    eglChooseConfig(display, configAttr, &config, 1, &found);
    require(found, "EGL config");
    EGLint const contextAttr[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    auto context = eglCreateContext(display, config, nullptr, contextAttr);
    require(eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, context), "EGL context");
    std::printf("%s | %s\n", glGetString(GL_VERSION), glGetString(GL_RENDERER));

    // cocos2d-x의 ccPositionTextureColor 셰이더와 같은 계산
    auto program = glCreateProgram();
    glAttachShader(program, shader(GL_VERTEX_SHADER,
        "attribute vec4 a_position; attribute vec2 a_texCoord; attribute vec4 a_color; uniform mat4 u_mvp;"
        "varying lowp vec4 v_color; varying mediump vec2 v_uv;"
        "void main() { gl_Position = u_mvp * a_position; v_color = a_color; v_uv = a_texCoord; }"));
    glAttachShader(program, shader(GL_FRAGMENT_SHADER,
        "precision lowp float; varying vec4 v_color; varying mediump vec2 v_uv; uniform sampler2D t;"
        "void main() { gl_FragColor = v_color * texture2D(t, v_uv); }"));
    char const* names[] = { "a_position", "a_color", "a_texCoord" };
    for (GLuint i = 0; i < 3; ++i) glBindAttribLocation(program, i, names[i]);
    glLinkProgram(program);
    glUseProgram(program);

    std::mt19937 rng(1);
    auto rnd = [&](float a, float b) { return a + (b - a) * float(rng() % 100001) / 100000.f; };

    GLuint tex[2], fbo, vbo, ibo;
    glGenTextures(2, tex);
    std::vector<std::uint8_t> texels(64 * 64 * 4);
    for (auto& t : texels) t = std::uint8_t(rng());
    glBindTexture(GL_TEXTURE_2D, tex[1]);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, W, H, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex[1], 0);
    require(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE, "FBO");
    glBindTexture(GL_TEXTURE_2D, tex[0]);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels.data());
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glViewport(0, 0, W, H);
    glEnable(GL_BLEND);
    glGenBuffers(1, &vbo);
    glGenBuffers(1, &ibo);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ibo);
    for (GLuint i = 0; i < 3; ++i) glEnableVertexAttribArray(i);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(Vertex), reinterpret_cast<void*>(offsetof(Vertex, x)));
    glVertexAttribPointer(1, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(Vertex), reinterpret_cast<void*>(offsetof(Vertex, r)));
    glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, sizeof(Vertex), reinterpret_cast<void*>(offsetof(Vertex, u)));

    struct Mode { GLenum src, dst; char const* name; };
    Mode const modes[] = {
        { GL_ONE, GL_ONE_MINUS_SRC_ALPHA, "normal" }, { GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, "alpha" },
        { GL_SRC_ALPHA, GL_ONE, "additive" }, { GL_ONE, GL_ONE, "additive premultiplied" },
        { GL_DST_COLOR, GL_ZERO, "multiply" },
    };
    std::size_t total = 0, kept = 0;
    double fullMs = 0, culledMs = 0, testMs = 0;
    std::vector<std::uint8_t> a(W * H * 4), b(W * H * 4);

    for (int round = 0; round < 50; ++round) {
        auto const& mode = modes[round % 5];
        std::size_t n = 2000;
        std::vector<Quad> quads(n);
        for (auto& q : quads) {
            float cx = rnd(-400, 1400), cy = rnd(-300, 850), s = rnd(1, 40), r = rnd(0, 6.283f);
            if (rng() % 10 == 0) s = 0;                 // 숨긴 스프라이트
            if (rng() % 200 == 0) s = 900;              // 화면을 덮는 큰 스프라이트
            std::uint8_t alpha = rng() % 3 ? std::uint8_t(rng()) : 0;
            bool premultiplied = rng() % 4 != 0;
            std::uint8_t c[3];
            for (auto& v : c) v = std::uint8_t(premultiplied ? rng() % 256 * alpha / 255 : rng());
            for (int k = 0; k < 4; ++k) {               // tl, bl, tr, br
                float x = (k & 2 ? s : -s), y = (k & 1 ? -s : s);
                q.v[k] = { cx + x * std::cos(r) - y * std::sin(r), cy + x * std::sin(r) + y * std::cos(r), 0,
                    c[0], c[1], c[2], alpha, float(k >> 1), float(k & 1) };
            }
            if (rng() % 50 == 0) q.v[rng() % 4].a = 255; // 꼭짓점마다 색이 다른 경우
        }
        std::vector<std::uint16_t> indices;
        for (std::size_t i = 0; i < n; ++i) for (int k : { 0, 1, 2, 3, 2, 1 }) indices.push_back(std::uint16_t(i * 4 + k));

        // 이동, 회전, 확대가 들어간 카메라. 절반은 원근 투영(cocos 기본값).
        float zoom = rnd(0.5f, 2), rot = rnd(-0.5f, 0.5f), co = std::cos(rot) * zoom, si = std::sin(rot) * zoom;
        float persp = round % 2 ? 1 / 600.f : 0;
        float sx = 2.f / W, sy = 2.f / H, tx = rnd(-1.5f, -0.5f), ty = rnd(-1.5f, -0.5f);
        float mvp[16] = { co * sx, si * sy, 0, persp * 0.1f, -si * sx, co * sy, 0, persp * 0.05f, 0, 0, 0, -persp, tx, ty, 0, 1 };

        glUniformMatrix4fv(glGetUniformLocation(program, "u_mvp"), 1, GL_FALSE, mvp);
        glBlendFunc(mode.src, mode.dst);
        glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(n * sizeof(Quad)), quads.data(), GL_STREAM_DRAW);

        auto draw = [&](std::vector<std::uint16_t> const& idx, std::size_t count, std::vector<std::uint8_t>& out) {
            glClearColor(0.3f, 0.5f, 0.7f, 1);
            glClear(GL_COLOR_BUFFER_BIT);
            glBufferData(GL_ELEMENT_ARRAY_BUFFER, GLsizeiptr(count * 12), idx.data(), GL_DYNAMIC_DRAW);
            glFinish();
            auto start = std::chrono::steady_clock::now();
            if (count) glDrawElements(GL_TRIANGLES, GLsizei(count * 6), GL_UNSIGNED_SHORT, nullptr);
            glFinish();
            double t = ms(start);
            glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, out.data());
            return t;
        };
        fullMs += draw(indices, n, a);
        std::vector<std::uint16_t> visible(n * 6);
        auto start = std::chrono::steady_clock::now();
        auto count = collectVisible(quads.data(), indices.data(), 0, n, Frustum(mvp), blendOf(mode.src, mode.dst), visible.data());
        testMs += ms(start);
        culledMs += draw(visible, count, b);
        total += n;
        kept += count;
        if (a != b) {
            std::size_t diff = 0;
            for (std::size_t i = 0; i < a.size(); ++i) diff += a[i] != b[i];
            std::printf("FAIL 장면 %d (%s): %zu 바이트 다름\n", round, mode.name, diff);
            return 1;
        }
    }
    require(glGetError() == GL_NO_ERROR, "GL 오류 없음");
    std::printf("ok   장면 50개 픽셀 일치 | 쿼드 %zu개 중 %.0f%% 제외 | 검사 비용 쿼드 1만 개당 %.3f ms\n",
        total, 100.0 * double(total - kept) / double(total), testMs / double(total) * 10000);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    std::mt19937 seeded(argc > 1 ? unsigned(std::atoi(argv[1])) : 1);
    fuzzUploads(program, seeded, 1000);
    std::printf("     그리기 시간(이 컴퓨터) %.2f -> %.2f ms/장면\n", fullMs / 50, culledMs / 50);
}
