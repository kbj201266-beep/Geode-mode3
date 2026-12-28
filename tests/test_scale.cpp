// 축소 렌더링(ScaledTarget)이 그림의 위치를 바꾸지 않고, 게임의 GL 상태를 되돌려 놓는지 실제 OpenGL ES 2로 확인한다.
// g++ -std=c++23 -O2 tests/test_scale.cpp -lEGL -lGLESv2 && EGL_PLATFORM=surfaceless ./a.out
#include <EGL/egl.h>
#include <GLES2/gl2.h>

#include "../src/ScaledTarget.hpp"

#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

static constexpr int W = 1200, H = 540; // 화면. 레벨은 (X, Y)에서 시작하는 w x h 영역에 그린다
static constexpr int X = 40, Y = 20, w = 1120, h = 500;
using Pixels = std::vector<std::uint8_t>;

static void check(bool ok, char const* what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) std::exit(1);
}

struct Scene { // 화면과 그 위에 그릴 무늬. 컨텍스트마다 새로 만든다.
    GLuint fbo = 0, color = 0, program = 0;
    Scene() {
        glGenTextures(1, &color);
        glBindTexture(GL_TEXTURE_2D, color);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, W, H, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glGenFramebuffers(1, &fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, color, 0);
        auto shader = [](GLenum type, char const* text) {
            auto s = glCreateShader(type);
            glShaderSource(s, 1, &text, nullptr);
            glCompileShader(s);
            return s;
        };
        program = glCreateProgram();
        glAttachShader(program, shader(GL_VERTEX_SHADER,
            "attribute vec2 p; varying highp vec2 v; void main() { v = p; gl_Position = vec4(p, 0.0, 1.0); }"));
        glAttachShader(program, shader(GL_FRAGMENT_SHADER,
            "precision highp float; varying highp vec2 v; uniform float detail;"
            "void main() {"
            "  vec3 c = vec3(v.x > 0.0 ? 0.8 : 0.2, v.y > 0.0 ? 0.8 : 0.2, 0.5);"
            "  gl_FragColor = vec4(mix(c, fract(vec3(v.x * 91.0, v.y * 57.0, v.x * v.y * 33.0)), detail), 0.4);"
            "}"));
        glBindAttribLocation(program, 0, "p");
        glLinkProgram(program);
        glEnableVertexAttribArray(0);
    }
    void clear() const {
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        glClearColor(1, 0, 1, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        glViewport(X, Y, w, h);
    }
    void draw(float detail, int layers = 1) const {
        static constexpr GLfloat quad[] = { -1, -1, 1, -1, -1, 1, 1, 1 };
        glUseProgram(program);
        glUniform1f(glGetUniformLocation(program, "detail"), detail);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, quad);
        for (int i = 0; i < layers; ++i) glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    }
    static Pixels read() {
        Pixels out(W * H * 4);
        glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, out.data());
        return out;
    }
};

static void present(gro::ScaledTarget& target) { // Quality.cpp의 endScaled와 같은 순서
    target.end();
    glUseProgram(target.program());
    glBindTexture(GL_TEXTURE_2D, target.texture());
    glDisable(GL_BLEND);
    target.draw();
}
static std::array<GLint, 7> state() {
    std::array<GLint, 7> s {};
    glGetIntegerv(GL_VIEWPORT, s.data());
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &s[4]);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &s[5]);
    glGetIntegerv(GL_RENDERBUFFER_BINDING, &s[6]);
    return s;
}
static bool sameRgb(Pixels const& a, Pixels const& b, int tolerance, int skipNearCenter) {
    for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) {
        if (std::abs(x - X - w / 2) < skipNearCenter || std::abs(y - Y - h / 2) < skipNearCenter) continue;
        for (int c = 0; c < 3; ++c) {
            auto i = std::size_t((y * W + x) * 4 + c);
            if (std::abs(a[i] - b[i]) > tolerance) return false;
        }
    }
    return true;
}

int main() {
    auto display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    check(eglInitialize(display, nullptr, nullptr), "EGL");
    eglBindAPI(EGL_OPENGL_ES_API);
    EGLint const configAttr[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_NONE };
    EGLConfig config;
    EGLint found = 0;
    eglChooseConfig(display, configAttr, &config, 1, &found);
    EGLint const contextAttr[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    auto context = eglCreateContext(display, config, nullptr, contextAttr);
    check(eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, context), "GL 컨텍스트");

    gro::ScaledTarget target;
    {
        Scene scene;
        scene.clear();
        auto before = state();
        check(target.prepare(w, h), "텍스처 준비");
        check(state() == before, "준비한 뒤 바인딩이 그대로");

        scene.draw(1);
        auto direct = Scene::read();
        scene.clear();
        check(target.begin() && target.drawingHere(), "작은 텍스처에 그리기 시작");
        scene.draw(1);
        present(target);
        // 영역의 시작 위치가 달라 보간의 반올림이 1/255만큼 다를 수 있다
        check(sameRgb(direct, Scene::read(), 1, 0), "100% 크기에서는 원본과 1/255 이내로 같고 영역 밖은 그대로");
        before[5] = GLint(target.texture());
        check(state() == before, "끝난 뒤 뷰포트와 프레임버퍼가 그대로");

        // 게임이 뷰포트를 되돌리는 상황
        scene.clear();
        target.fixViewport();
        check(state()[2] == w, "쓰지 않을 때는 뷰포트를 건드리지 않음");
        check(target.prepare(w / 2, h / 2) && target.begin(), "절반 크기로 변경");
        glBindFramebuffer(GL_FRAMEBUFFER, scene.fbo); // 셰이더 효과가 자기 렌더 텍스처에 그리는 동안
        glViewport(0, 0, 77, 55);
        target.fixViewport();
        check(state()[2] == 77 && !target.drawingHere(), "다른 렌더 텍스처에 그리는 동안은 뷰포트를 건드리지 않음");
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        target.end();
        check(target.begin(), "다시 시작");
        glViewport(X, Y, w, h);
        check(!target.drawingHere(), "뷰포트가 어긋난 것을 알아챔");
        target.fixViewport();
        check(target.drawingHere(), "뷰포트를 작은 텍스처에 맞춤");
        target.end();

        for (int percent : { 40, 50, 70, 85 }) {
            scene.clear();
            scene.draw(0);
            auto full = Scene::read();
            scene.clear();
            check(target.prepare(w * percent / 100, h * percent / 100) && target.begin(), "크기 변경");
            scene.draw(0);
            present(target);
            char name[96];
            std::snprintf(name, sizeof(name), "%d%%에서 상하좌우와 위치가 원본과 같음", percent);
            check(sameRgb(full, Scene::read(), 1, 3), name);
        }

        auto cost = [&](int percent) {
            target.prepare(w * percent / 100, h * percent / 100);
            glEnable(GL_BLEND);
            glFinish();
            auto start = std::chrono::steady_clock::now();
            for (int i = 0; i < 10; ++i) {
                scene.clear();
                if (percent < 100) target.begin();
                glEnable(GL_BLEND);
                scene.draw(1, 20);
                if (percent < 100) present(target);
                glFinish();
            }
            return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count() / 10;
        };
        double full = cost(100), reduced = cost(70);
        std::printf("     화면을 20번 덮는 장면(이 컴퓨터): 100%% %.1f ms, 70%% %.1f ms\n", full, reduced);
        check(glGetError() == GL_NO_ERROR, "GL 오류 없음");
    }

    // 앱을 나갔다 오면 컨텍스트가 새로 만들어지고 이전 번호는 없는 것이거나 다른 객체의 것이 된다
    auto second = eglCreateContext(display, config, nullptr, contextAttr);
    eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, second);
    Scene scene;
    scene.clear();
    auto before = state();
    check(target.exists() && !target.begin(), "사라진 텍스처에 그리지 않음");
    check(state() == before && !target.exists(), "그때도 상태는 그대로");
    check(target.prepare(w / 2, h / 2) && target.begin(), "새 컨텍스트에서 다시 만듦");
    scene.draw(0);
    present(target);
    target.destroy();
    check(!target.exists() && glGetError() == GL_NO_ERROR, "해제");
}
