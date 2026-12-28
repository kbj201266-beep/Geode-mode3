#pragma once
// 스프라이트 묶음(아틀라스)을 그리기 직전에, GPU로 보낼 양을 줄인다.
//  - 보이는 쿼드만 보낸다        : 내용이 바뀌었으면 쿼드를, 그대로면 인덱스만 추려서
//  - 내용이 그대로면 보내지 않는다 : 게임은 값이 같아도 "바뀌었다"고 표시하는 일이 있다
// 그리기 자체는 원본에 맡긴다. GL 선언은 이 파일보다 먼저 포함할 것.
// 게임/Geode에 의존하지 않는다 (tests/test_gl.cpp 에서 원본 방식과 픽셀 단위로 비교).

#include "QuadCull.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace gro {
    // 게임이 가진 아틀라스. 버퍼는 원본이 만든 것을 그대로 쓴다.
    struct AtlasView {
        cull::Quad const* quads;
        std::uint16_t const* indices;
        GLuint vertexBuffer;
        GLuint indexBuffer;
        std::size_t total;
        std::size_t capacity;
        bool dirty; // quads가 버퍼보다 새것이다. 처리한 뒤의 값을 원본에 돌려줄 것
    };

    struct DrawPlan {
        std::size_t count; // 0이면 그릴 것이 없다
        std::size_t start;
        std::uint16_t const* indices; // 원본이 읽을 인덱스 (nullptr이면 원래 것)
    };

    struct DrawOptions {
        cull::Frustum const* frustum = nullptr; // 안 보이는 것을 빼도 될 때만
        cull::Blend blend = cull::Blend::Unknown;
        bool skipUnchanged = false;
        bool stream = false; // 새 버퍼를 받아 써서 GPU를 기다리지 않는다
    };

    class AtlasUploader {
    public:
        static constexpr std::size_t kMinQuads = 64; // 이보다 작으면 얻을 것보다 부가 비용이 크다

        struct Saved {
            std::uint64_t quads = 0;          // 그리라고 요청받은 쿼드
            std::uint64_t hidden = 0;         // 그중 보이지 않아 뺀 것
            std::uint64_t sentBytes = 0;      // 보낸 정점 데이터
            std::uint64_t unchangedBytes = 0; // 내용이 같아 보내지 않은 것
        };

        // 묶음마다 하나씩 둔다
        class State {
            friend AtlasUploader;
            enum class Mirror {
                // 버퍼는 원본이 관리하는 그대로다
                Original,
                // 아래는 우리가 필요한 만큼만 받은 버퍼다. 원본이 쓰기에는 작을 수 있으므로 바뀐 내용도 우리가 보낸다.
                Owned,   // 앞에서부터 sent개의 쿼드가 들어 있다
                Tracked, // Owned이고, 그 내용이 copy에도 있다
                Compact, // 마지막에 보이던 쿼드만 들어 있다
            };
            Mirror mirror = Mirror::Original;
            bool compactIndices = false;
            std::vector<cull::Quad> copy; // Tracked일 때 버퍼의 내용
            std::size_t bytes = 0;        // 우리가 만든 버퍼의 크기 = 우리가 채운 버퍼라는 표시
            std::size_t sent = 0;
            int rest = 0;                 // 뺄 것이 거의 없던 묶음은 몇 번 쉬었다가 다시 본다
            int restLength = 0;
            int changes = 0; // 연속으로 내용이 바뀐 횟수
            int still = 0;   // 연속으로 내용이 그대로인 횟수
            bool sparse = false; // 지난번에 많이 뺄 수 있었다

        public:
            void freeCopy() {
                if (mirror == Mirror::Tracked) mirror = Mirror::Owned;
                copy = {};
            }
        };

        // 전부 안 보이는가. 이때는 드로우콜 하나를 통째로 아낄 수 있으므로 작은 묶음에서도 볼 만하다.
        static bool allHidden(AtlasView const& a, std::size_t n, std::size_t start, DrawOptions const& o) {
            return o.frustum && !cull::anyVisible(a.quads + start, n, *o.frustum, o.blend);
        }

        // 원본이 plan대로 그리기만 하면 되도록 버퍼를 맞춘다. [start, start + n)은 용량 안이어야 한다.
        DrawPlan prepare(State& s, AtlasView& a, std::size_t n, std::size_t start, DrawOptions const& options) {
            validate(s, a);
            if ((s.mirror == Mirror::Owned || s.mirror == Mirror::Tracked) && s.sent < start + n) a.dirty = true;
            if (a.dirty && unchanged(s, a, n, start)) {
                a.dirty = false;
                s.changes = 0;
                saved.unchangedBytes += n * sizeof(cull::Quad);
            }
            if (a.dirty && ++s.changes > retryAfter) s.changes = 1;
            s.still = a.dirty ? 0 : s.still + 1;
            bool large = n >= kMinQuads;

            if (options.frustum && large && !resting(s)) {
                // 자주 바뀌고 많이 빠지는 묶음은 보이는 쿼드만 보내는 편이 싸다. 전부 보내면 뒤에 인덱스만 바꾸면 된다.
                bool compact = start == 0 && s.sparse && s.changes > kMaxChanges && s.still < kStillDraws;
                auto kept = compact ? collectQuads(a, n, options) : collectIndices(a, n, start, options);
                s.sparse = kept * 10 < n * 7;
                if ((n - kept) * 20 >= n) { // 5% 이상
                    s.restLength = 0;
                    saved.quads += n;
                    saved.hidden += n - kept;
                    if (kept == 0) return { 0, 0, nullptr }; // dirty로 남겨 두었다가 보일 때 보낸다
                    if (compact) {
                        restoreIndices(s, a);
                        sendCompact(s, a, kept);
                        return { kept, 0, nullptr };
                    }
                    sendAll(s, a, n, start, options);
                    sendIndices(a, m_indices.data(), kept);
                    s.compactIndices = true;
                    return { kept, 0, m_indices.data() };
                }
                s.restLength = std::min(s.restLength * 2 + 15, 120);
                s.rest = s.restLength;
            }
            if (large) saved.quads += n;
            restoreIndices(s, a);
            if (large || s.mirror != Mirror::Original) sendAll(s, a, n, start, options); // 아니면 원본이 보낸다
            return { n, start, nullptr };
        }

        // 최적화 없이 그려도 되도록 버퍼를 원래대로 돌려놓는다
        void restore(State& s, AtlasView& a) {
            validate(s, a);
            restoreIndices(s, a);
            if (s.mirror == Mirror::Original) return;
            create(s, a, a.capacity, a.capacity, a.quads);
            s.mirror = Mirror::Original;
            a.dirty = false;
        }

        Saved saved;
        int retryAfter = 60;    // 계속 바뀌던 묶음도 이만큼 보낸 뒤에는 정말 바뀌는지 다시 확인한다
        std::size_t budget = 0; // 이번 프레임에 새 버퍼로 더 쓸 수 있는 메모리. 부르는 쪽이 프레임마다 채운다

    private:
        using Mirror = State::Mirror;
        static constexpr int kStillDraws = 4;    // 이만큼 그대로면 전부 보내 두고 인덱스만 추린다
        static constexpr int kMaxChanges = 3;    // 연속으로 이만큼 바뀌면 비교용 사본을 그만 만든다

        static constexpr GLsizeiptr bytesOf(std::size_t quads) {
            return static_cast<GLsizeiptr>(quads * sizeof(cull::Quad));
        }

        // "바뀌었다"고 표시되었지만 마지막으로 보낸 것과 같은가
        static bool unchanged(State const& s, AtlasView const& a, std::size_t n, std::size_t start) {
            return s.mirror == Mirror::Tracked && s.copy.size() >= start + n
                && std::memcmp(s.copy.data() + start, a.quads + start, n * sizeof(cull::Quad)) == 0;
        }

        bool take(std::size_t bytes) {
            if (bytes > budget) return false;
            budget -= bytes;
            return true;
        }

        static bool resting(State& s) {
            if (s.rest == 0) return false;
            --s.rest;
            return true;
        }

        // 게임이 버퍼를 새로 만들었으면(용량 변경, 앱 복귀, 같은 주소에 생긴 다른 아틀라스) 우리가 기억하는 내용은
        // 버퍼와 다르다. 우리가 채운 버퍼는 원본이 만들 수 없는 크기로 잡아 두므로 크기로 구별한다.
        static void validate(State& s, AtlasView& a) {
            if (s.mirror == Mirror::Original) return;
            GLint size = 0;
            glBindBuffer(GL_ARRAY_BUFFER, a.vertexBuffer);
            glGetBufferParameteriv(GL_ARRAY_BUFFER, GL_BUFFER_SIZE, &size);
            glBindBuffer(GL_ARRAY_BUFFER, 0);
            if (static_cast<std::size_t>(size) == s.bytes) return;
            s.mirror = Mirror::Original;
            a.dirty = true;
        }

        std::size_t collectIndices(AtlasView const& a, std::size_t n, std::size_t start, DrawOptions const& o) {
            if (m_indices.size() < n * 6) m_indices.resize(n * 6);
            return cull::collectVisible(a.quads, a.indices, start, n, *o.frustum, o.blend, m_indices.data());
        }
        std::size_t collectQuads(AtlasView const& a, std::size_t n, DrawOptions const& o) {
            if (m_quads.size() < n) m_quads.resize(n);
            return cull::collectVisible(a.quads, n, *o.frustum, o.blend, m_quads.data());
        }

        static void sendIndices(AtlasView const& a, std::uint16_t const* data, std::size_t quads) {
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, a.indexBuffer);
            glBufferData(
                GL_ELEMENT_ARRAY_BUFFER, static_cast<GLsizeiptr>(quads * 6 * sizeof(std::uint16_t)), data, GL_DYNAMIC_DRAW
            );
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
        }
        static void restoreIndices(State& s, AtlasView const& a) {
            if (!s.compactIndices) return;
            sendIndices(a, a.indices, a.capacity);
            s.compactIndices = false;
        }

        // m_quads에 모아 둔 보이는 쿼드를 버퍼 앞부분에 채운다
        void sendCompact(State& s, AtlasView& a, std::size_t kept) {
            create(s, a, roomFor(kept), kept, m_quads.data());
            s.mirror = Mirror::Compact;
            a.dirty = false;
        }

        // 버퍼의 [start, start + n)이 quads와 같아지게 한다
        void sendAll(State& s, AtlasView& a, std::size_t n, std::size_t start, DrawOptions const& options) {
            auto used = std::min(std::max(a.total, start + n), a.capacity);
            if (!a.dirty && s.mirror != Mirror::Compact) return;
            a.dirty = false;
            bool track = options.skipUnchanged && s.changes <= kMaxChanges;
            bool fresh = (track || options.stream) && take(static_cast<std::size_t>(bytesOf(roomFor(used))));
            if (!fresh && s.mirror == Mirror::Original) return overwrite(a, start, n);

            if (fresh || s.bytes < static_cast<std::size_t>(bytesOf(used))) create(s, a, roomFor(used), used, a.quads);
            else overwrite(a, 0, used);
            s.sent = used;
            s.mirror = fresh && track ? Mirror::Tracked : Mirror::Owned;
            if (s.mirror == Mirror::Tracked) s.copy.assign(a.quads, a.quads + used);
        }

        // 크기가 매번 달라지면 드라이버가 메모리를 재사용하지 못한다
        static constexpr std::size_t roomFor(std::size_t quads) { return (quads + 127) / 128 * 128; }

        void overwrite(AtlasView const& a, std::size_t start, std::size_t n) {
            glBindBuffer(GL_ARRAY_BUFFER, a.vertexBuffer);
            glBufferSubData(GL_ARRAY_BUFFER, bytesOf(start), bytesOf(n), a.quads + start);
            glBindBuffer(GL_ARRAY_BUFFER, 0);
            saved.sentBytes += n * sizeof(cull::Quad);
        }

        // GPU가 이전 내용으로 그리는 중이어도 기다리지 않도록 새 저장소를 받아 채운다
        void create(State& s, AtlasView const& a, std::size_t room, std::size_t used, cull::Quad const* data) {
            s.bytes = static_cast<std::size_t>(bytesOf(room)) + 4; // 쿼드 크기로 나누어떨어지지 않는 크기 = 표시
            glBindBuffer(GL_ARRAY_BUFFER, a.vertexBuffer);
            glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(s.bytes), nullptr, GL_STREAM_DRAW);
            glBufferSubData(GL_ARRAY_BUFFER, 0, bytesOf(used), data);
            glBindBuffer(GL_ARRAY_BUFFER, 0);
            saved.sentBytes += used * sizeof(cull::Quad);
        }

        std::vector<std::uint16_t> m_indices;
        std::vector<cull::Quad> m_quads;
    };
}
