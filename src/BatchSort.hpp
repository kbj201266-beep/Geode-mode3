#pragma once
// 거의 정렬된 배열을 빠르게 정렬한다. 결과는 안정적인 삽입 정렬과 같다.
// 게임/Geode에 의존하지 않는다 (tests/test_core.cpp 로 검증).

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace gro {
    // cocos의 정렬 기준: zOrder가 먼저, 같으면 추가된 순서
    constexpr std::int64_t sortKey(int zOrder, unsigned int orderOfArrival) {
        return static_cast<std::int64_t>(zOrder) * (std::int64_t { 1 } << 32) + orderOfArrival;
    }

    template <class T>
    class NearlySorted {
    public:
        // 배열을 바꿨으면 true. key(T)는 원소마다 한 번만 부른다.
        template <class Key>
        bool sort(T* data, std::size_t n, Key const& key) {
            m_items.resize(n);
            for (std::size_t i = 0; i < n; ++i) m_items[i] = { key(data[i]), data[i] };
            auto less = [](Item const& a, Item const& b) { return a.key < b.key; };
            // 새로 나타난 오브젝트는 배열 끝에 붙으므로 앞부분은 대개 이미 정렬되어 있다
            auto middle = std::is_sorted_until(m_items.begin(), m_items.end(), less);
            if (middle == m_items.end()) return false;
            std::stable_sort(middle, m_items.end(), less);
            std::inplace_merge(m_items.begin(), middle, m_items.end(), less);
            for (std::size_t i = 0; i < n; ++i) data[i] = m_items[i].value;
            return true;
        }

    private:
        struct Item {
            std::int64_t key;
            T value;
        };
        std::vector<Item> m_items; // 매번 할당하지 않도록 재사용
    };
}
