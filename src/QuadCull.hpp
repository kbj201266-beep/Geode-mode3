#pragma once
// 그려도 화면이 한 픽셀도 바뀌지 않는 쿼드를 찾아 인덱스 목록에서 뺀다. 순서는 그대로 둔다.
// 게임/Geode/GL에 의존하지 않는다 (tests/test_core.cpp, tests/test_gl.cpp 로 검증).

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace gro::cull {
    // cocos의 ccV3F_C4B_T2F, ccV3F_C4B_T2F_Quad와 메모리 배치가 같다 (Optimizer.cpp에서 static_assert)
    struct Vertex {
        float x, y, z;
        std::uint8_t r, g, b, a;
        float u, v;
    };
    struct Quad {
        Vertex v[4];
    };

    // 색이 화면에 아무것도 더하지 않는 조건은 블렌드 방식에 따라 다르다
    enum class Blend {
        Unknown,     // 투명도로 판단하지 않는다
        AlphaScaled, // src = SRC_ALPHA : 알파가 0이면 무효
        Premultiplied // src = ONE       : RGBA가 모두 0이어야 무효
    };
    // GL 상수: ONE = 1, SRC_ALPHA = 0x302, ONE_MINUS_SRC_ALPHA = 0x303
    constexpr Blend blendOf(unsigned src, unsigned dst) {
        if (dst != 1 && dst != 0x303) return Blend::Unknown; // 그 외에는 투명한 색도 배경을 바꿀 수 있다
        if (src == 0x302) return Blend::AlphaScaled;
        if (src == 1) return Blend::Premultiplied;
        return Blend::Unknown;
    }

    inline bool transparent(Quad const& q, Blend blend) {
        if (blend == Blend::Unknown) return false;
        std::uint8_t rgb = 0, a = 0;
        for (auto const& v : q.v) {
            rgb |= v.r | v.g | v.b;
            a |= v.a;
        }
        return a == 0 && (blend == Blend::AlphaScaled || rgb == 0);
    }

    // 화면의 네 경계. 열 우선(OpenGL) MVP 행렬에서 만든다.
    struct Frustum {
        float p[4][4];

        explicit Frustum(float const* m) {
            // CPU와 GPU의 반올림 차이로 가장자리 픽셀이 달라지지 않도록 화면보다 1% 넓게 잡는다
            constexpr float kMargin = 1.01f;
            for (int c = 0; c < 4; ++c) {
                float x = m[c * 4], y = m[c * 4 + 1], w = m[c * 4 + 3] * kMargin;
                p[0][c] = w + x;
                p[1][c] = w - x;
                p[2][c] = w + y;
                p[3][c] = w - y;
            }
        }

        // 네 꼭짓점이 모두 같은 경계의 바깥이면 화면에 닿을 수 없다. NaN이 있으면 항상 false(그린다).
        bool outside(Quad const& q) const {
            unsigned common = 0xf;
            for (auto const& v : q.v) {
                unsigned code = 0;
                for (unsigned i = 0; i < 4; ++i) {
                    code |= unsigned(p[i][0] * v.x + p[i][1] * v.y + p[i][2] * v.z + p[i][3] < 0) << i;
                }
                common &= code;
                if (!common) return false; // 보이는 쿼드는 대부분 첫 꼭짓점에서 끝난다
            }
            return true;
        }
    };

    // 네 꼭짓점이 한 점이면 넓이가 없다. cocos가 숨긴 스프라이트가 이렇게 된다.
    inline bool collapsed(Quad const& q) {
        auto const& o = q.v[0];
        return (o.x == q.v[1].x) & (o.x == q.v[2].x) & (o.x == q.v[3].x)
            & (o.y == q.v[1].y) & (o.y == q.v[2].y) & (o.y == q.v[3].y);
    }

    // [start, start + n) 중 보이는 쿼드의 인덱스(쿼드당 6개)를 out에 차례로 복사하고 쿼드 수를 돌려준다.
    // 원래 인덱스를 그대로 옮기므로 삼각형을 나누는 방향도 원본과 같다.
    inline std::size_t collectVisible(
        Quad const* quads, std::uint16_t const* indices, std::size_t start, std::size_t n, Frustum const& frustum,
        Blend blend, std::uint16_t* out
    ) {
        std::size_t kept = 0;
        for (std::size_t i = start; i < start + n; ++i) {
            auto const& q = quads[i];
            // 항상 복사하고 보일 때만 전진한다. 보임/안 보임이 섞여 있어도 분기 예측 실패가 적다.
            std::memcpy(out + kept * 6, indices + i * 6, 6 * sizeof(std::uint16_t));
            kept += !(collapsed(q) || transparent(q, blend) || frustum.outside(q));
        }
        return kept;
    }
}
