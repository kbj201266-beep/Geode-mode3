#pragma once
// 작은 텍스처에 그린 뒤 화면 크기로 늘린다(Level Resolution 옵션). OpenGL (ES) 2 함수만 쓴다.
// GL 선언은 이 파일보다 먼저 포함할 것. 게임/Geode에 의존하지 않는다 (tests/test_scale.cpp 로 검증).

#include <cstddef>

namespace gro {
    class ScaledTarget {
    public:
        // 크기에 맞는 텍스처를 준비한다. 만들 수 없으면 false. 바꾼 바인딩은 원래대로 돌려놓는다.
        bool prepare(GLsizei width, GLsizei height) {
            if (m_fbo && m_width == width && m_height == height) return true;
            destroy();
            m_width = width;
            m_height = height;

            GLint oldTexture = 0, oldBuffer = 0, oldFbo = 0;
            glGetIntegerv(GL_TEXTURE_BINDING_2D, &oldTexture);
            glGetIntegerv(GL_RENDERBUFFER_BINDING, &oldBuffer);
            glGetIntegerv(GL_FRAMEBUFFER_BINDING, &oldFbo);

            glGenTextures(1, &m_texture);
            glBindTexture(GL_TEXTURE_2D, m_texture);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glGenRenderbuffers(1, &m_depth);
            glBindRenderbuffer(GL_RENDERBUFFER, m_depth);
            glRenderbufferStorage(GL_RENDERBUFFER, kDepth24Stencil8, width, height);

            glGenFramebuffers(1, &m_fbo);
            glBindFramebuffer(GL_FRAMEBUFFER, m_fbo);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m_texture, 0);
            glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, m_depth);
            glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_STENCIL_ATTACHMENT, GL_RENDERBUFFER, m_depth);
            bool ok = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE && buildProgram();

            glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(oldFbo));
            glBindRenderbuffer(GL_RENDERBUFFER, static_cast<GLuint>(oldBuffer));
            glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(oldTexture));
            if (!ok) destroy();
            return ok;
        }

        // 이제부터 작은 텍스처에 그린다. GL 컨텍스트가 바뀌어 텍스처가 사라졌으면 아무것도 바꾸지 않고 false.
        bool begin() {
            glGetIntegerv(GL_FRAMEBUFFER_BINDING, &m_outerFbo);
            glGetIntegerv(GL_VIEWPORT, m_outerViewport);
            glBindFramebuffer(GL_FRAMEBUFFER, m_fbo);
            GLint attached = 0;
            if (glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE) {
                glGetFramebufferAttachmentParameteriv(
                    GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &attached
                );
            }
            if (!attached || static_cast<GLuint>(attached) != m_texture) {
                glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(m_outerFbo));
                forget();
                return false;
            }
            m_active = true;
            glViewport(0, 0, m_width, m_height);
            glClearColor(0, 0, 0, 1); // 게임이 화면을 지울 때와 같은 색
            glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
            return true;
        }

        void end() {
            m_active = false;
            glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(m_outerFbo));
            glViewport(m_outerViewport[0], m_outerViewport[1], m_outerViewport[2], m_outerViewport[3]);
        }

        // 게임이 뷰포트를 화면 전체로 되돌린 직후에 부른다
        void fixViewport() const {
            if (m_active && bound()) glViewport(0, 0, m_width, m_height);
        }

        // 지금 작은 텍스처의 전체에 그리고 있는가
        bool drawingHere() const {
            GLint v[4];
            glGetIntegerv(GL_VIEWPORT, v);
            return bound() && v[0] == 0 && v[1] == 0 && v[2] == m_width && v[3] == m_height;
        }

        // 지금의 뷰포트를 가득 채워 그린다. 부르기 전에 VAO 0, 0번 정점 속성만 켬, program(), 0번 유닛에 texture(),
        // 섞지 않는 블렌딩으로 맞춰 둘 것 (게임은 이 상태들을 따로 기억하므로 여기서 바꾸지 않는다).
        void draw() const {
            static constexpr GLfloat kTriangle[] = { -1, -1, 3, -1, -1, 3 };
            bool depth = glIsEnabled(GL_DEPTH_TEST);
            if (depth) glDisable(GL_DEPTH_TEST);
            glBindBuffer(GL_ARRAY_BUFFER, 0);
            glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, kTriangle);
            glDrawArrays(GL_TRIANGLES, 0, 3);
            if (depth) glEnable(GL_DEPTH_TEST);
        }

        void destroy() {
            if (m_fbo) glDeleteFramebuffers(1, &m_fbo);
            if (m_depth) glDeleteRenderbuffers(1, &m_depth);
            if (m_texture) glDeleteTextures(1, &m_texture);
            if (m_program) glDeleteProgram(m_program);
            forget();
        }
        // 컨텍스트가 사라졌을 때: 번호가 다른 객체의 것이 되었을 수 있으므로 지우지 않고 잊기만 한다
        void forget() {
            m_fbo = m_depth = m_texture = m_program = 0;
            m_width = m_height = 0;
            m_active = false;
        }

        bool exists() const { return m_fbo != 0; }
        bool active() const { return m_active; }
        GLint const* outerViewport() const { return m_outerViewport; }
        GLuint texture() const { return m_texture; }
        GLuint program() const { return m_program; }

    private:
        static constexpr GLenum kDepth24Stencil8 = 0x88F0; // 데스크톱과 ES에서 이름만 다르고 값은 같다

        bool bound() const {
            GLint fbo = 0;
            glGetIntegerv(GL_FRAMEBUFFER_BINDING, &fbo);
            return m_fbo && static_cast<GLuint>(fbo) == m_fbo;
        }

        static GLuint compile(GLenum type, char const* source) {
            auto shader = glCreateShader(type);
            glShaderSource(shader, 1, &source, nullptr);
            glCompileShader(shader);
            return shader;
        }

        bool buildProgram() {
            auto vertex = compile(GL_VERTEX_SHADER,
                "attribute vec2 a_position;\n"
                "varying vec2 v_uv;\n"
                "void main() { v_uv = a_position * 0.5 + 0.5; gl_Position = vec4(a_position, 0.0, 1.0); }\n");
            // mediump으로는 1024픽셀이 넘는 텍스처의 좌표를 정확히 나타낼 수 없다
            auto fragment = compile(GL_FRAGMENT_SHADER,
                "#ifdef GL_ES\n"
                "#ifdef GL_FRAGMENT_PRECISION_HIGH\n"
                "precision highp float;\n"
                "#else\n"
                "precision mediump float;\n"
                "#endif\n"
                "#endif\n"
                "varying vec2 v_uv;\n"
                "uniform sampler2D u_texture;\n"
                "void main() { gl_FragColor = vec4(texture2D(u_texture, v_uv).rgb, 1.0); }\n");
            m_program = glCreateProgram();
            glAttachShader(m_program, vertex);
            glAttachShader(m_program, fragment);
            glBindAttribLocation(m_program, 0, "a_position");
            glLinkProgram(m_program);
            glDeleteShader(vertex);
            glDeleteShader(fragment);
            GLint linked = 0;
            glGetProgramiv(m_program, GL_LINK_STATUS, &linked);
            return linked != 0;
        }

        GLuint m_fbo = 0;
        GLuint m_depth = 0;
        GLuint m_texture = 0;
        GLuint m_program = 0;
        GLsizei m_width = 0;
        GLsizei m_height = 0;
        GLint m_outerFbo = 0;
        GLint m_outerViewport[4] {};
        bool m_active = false;
    };
}
