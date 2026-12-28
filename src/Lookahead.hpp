#pragma once
// 목록을 차례로 처리하는 함수가 곧 쓸 원소를 조금 앞서 알려 준다. 그 원소의 메모리를 미리 캐시에 올리는 데 쓴다.
// 게임/Geode에 의존하지 않는다 (tests/test_core.cpp 로 검증).

#include <algorithm>

namespace gro {
    // List: num(개수)과 arr(포인터 배열)이 있는 목록. 처리 도중에 목록이 바뀔 수 있으므로 매번 다시 읽는다.
    template <class List>
    class Lookahead {
    public:
        static constexpr unsigned kDistance = 8; // 이만큼 앞의 원소까지 알린다
        static constexpr unsigned kSearch = 32;  // 건너뛴 원소가 있으면 이만큼 앞까지 찾아본다

        template <class Fn>
        void begin(List* list, Fn&& touch) {
            m_list = list;
            m_at = m_next = 0;
            announce(touch);
        }
        void end() { m_list = nullptr; }
        bool active() const { return m_list != nullptr; }

        // element를 처리하는 중이다. 목록에 없는 원소면 아무 일도 하지 않는다.
        template <class Fn>
        void visit(void const* element, Fn&& touch) {
            auto at = m_at;
            auto limit = std::min<unsigned>(at + kSearch, m_list->num);
            while (at < limit && m_list->arr[at] != element) ++at;
            if (at >= limit) return;
            m_at = at + 1;
            announce(touch);
        }

    private:
        template <class Fn>
        void announce(Fn& touch) {
            auto end = std::min<unsigned>(m_at + kDistance, m_list->num);
            for (m_next = std::max(m_next, m_at); m_next < end; ++m_next) touch(m_list->arr[m_next]);
        }

        List* m_list = nullptr;
        unsigned m_at = 0;   // 다음에 처리할 원소
        unsigned m_next = 0; // 다음에 알릴 원소
    };
}
