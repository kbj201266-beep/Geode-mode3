#pragma once
// 표본을 함수별, 호출 경로별로 모아 어디에 시간이 드는지 정리한다.
// 게임/Geode에 의존하지 않는다 (tests/test_profile.cpp 로 검증).

#if defined(__linux__) // 안드로이드 포함

#include "Symbols.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <iterator>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace gro {
    class CpuProfile {
    public:
        struct Row {
            int function;
            std::uint32_t count;
        };

        // 훅이 걸린 게임 함수 하나. begin~end는 훅 처리기의 코드가 있는 구간이다.
        struct Hook {
            std::uintptr_t begin, end;
            std::string name;
            std::uint32_t count = 0;
        };

        // gameAddress: 게임 라이브러리 안의 아무 주소
        explicit CpuProfile(std::uintptr_t gameAddress) : m_symbols(gameAddress) { clear(); }

        // 구간은 서로 겹치지 않아야 한다
        void setHooks(std::vector<Hook> hooks) {
            m_hooks = std::move(hooks);
            std::ranges::sort(m_hooks, {}, &Hook::begin);
            m_hookSamples = 0;
        }

        void clear() {
            m_nodes.assign(1, {});
            m_children.clear();
            m_functions.clear();
            m_leaves.clear();
            m_cpus = {};
            m_samples = 0;
            for (auto& hook : m_hooks) hook.count = 0;
            m_hookSamples = 0;
        }

        // frames: Sampler::drain이 주는 형식
        void add(std::span<std::uintptr_t const> frames, int cpu) {
            if (frames.empty()) return;
            addHook(frames);
            m_stack.clear();
            int leaf = m_symbols.find(frames[0]);
            if (leaf) m_stack.push_back(leaf);
            // 잎 함수는 호출자를 스택에 저장하지 않으므로 링크 레지스터에서 찾는다.
            // 함수 안에서 다른 함수를 부른 뒤라면 링크 레지스터는 자기 자신을 가리킨다.
            if (frames.size() > 1 && frames[1] && (frames.size() < 3 || frames[1] != frames[2])) {
                int caller = m_symbols.find(callSite(frames[1]));
                if (caller && caller != leaf) m_stack.push_back(caller);
            }
            for (std::size_t i = 2; i < frames.size(); ++i) {
                int f = m_symbols.find(callSite(frames[i]));
                if (!f) break; // 프레임 포인터를 쓰지 않는 코드를 만나 사슬이 끊겼다
                if (m_stack.empty() || m_stack.back() != f) m_stack.push_back(f);
            }
            if (m_stack.empty()) m_stack.push_back(0);

            // 게임 바깥(자바 쪽)의 호출자는 버린다
            auto outermost = std::ranges::find_if(m_stack.rbegin(), m_stack.rend(), [&](int f) {
                return m_symbols.inMainModule(f);
            });
            if (outermost != m_stack.rend()) m_stack.erase(outermost.base(), m_stack.end());
            else m_stack.resize(1);

            ++m_samples;
            ++m_cpus[static_cast<std::size_t>(cpu) % m_cpus.size()];
            if (m_symbols.inMainModule(leaf)) ++m_leaves[frames[0]];
            int node = 0;
            ++m_nodes[0].total;
            for (auto f = m_stack.rbegin(); f != m_stack.rend(); ++f) {
                node = child(node, *f);
                ++m_nodes[static_cast<std::size_t>(node)].total;
                auto& stats = m_functions[*f];
                if (stats.lastSample != m_samples) { // 재귀 호출은 한 번만 센다
                    stats.lastSample = m_samples;
                    ++stats.total;
                }
            }
            ++m_nodes[static_cast<std::size_t>(node)].self;
            ++m_functions[m_stack.front()].self;
        }

        std::uint64_t samples() const { return m_samples; }
        Symbols& symbols() { return m_symbols; }
        double percent(std::uint32_t count) const {
            return m_samples ? 100.0 * count / static_cast<double>(m_samples) : 0;
        }
        std::array<std::uint32_t, 32> const& cpus() const { return m_cpus; }

        // 그 함수 자신의 코드를 실행 중이던 표본이 많은 순서
        std::vector<Row> bySelf() const { return rows(&Totals::self); }
        // 그 함수가 부른 함수들까지 포함해 많은 순서
        std::vector<Row> byTotal() const { return rows(&Totals::total); }

        // 모드의 코드나 훅을 거치는 데 든 시간. 훅이 걸린 함수별로 많은 순서
        std::vector<Hook> byHook() const {
            std::vector<Hook> out;
            std::ranges::copy_if(m_hooks, std::back_inserter(out), [](Hook const& h) { return h.count > 0; });
            std::ranges::stable_sort(out, std::greater {}, &Hook::count);
            return out;
        }
        std::uint32_t hookSamples() const { return m_hookSamples; }

        // 게임 함수 안에서 표본이 찍힌 주소와 횟수
        std::unordered_map<std::uintptr_t, std::uint32_t> const& leaves() const { return m_leaves; }

        // 호출 경로. minPercent보다 작은 가지는 뺀다.
        std::string tree(double minPercent) const {
            std::string out;
            printTree(0, 0, minPercent, out);
            return out;
        }

    private:
        struct Node {
            int function = 0;
            int first = -1, next = -1; // 첫 자식, 다음 형제
            std::uint32_t self = 0, total = 0;
        };
        struct Totals {
            std::uint32_t self = 0, total = 0;
            std::uint64_t lastSample = 0;
        };

        // 되돌아갈 주소는 호출 명령 다음을 가리키므로 호출 명령 쪽으로 옮긴다
        static std::uintptr_t callSite(std::uintptr_t back) { return back ? back - 1 : 0; }

        // 안쪽부터 보아 게임 코드보다 훅 처리기를 먼저 만나면, 그 함수에 걸린 훅 때문에 쓴 시간이다
        void addHook(std::span<std::uintptr_t const> frames) {
            for (std::size_t i = 0; i < frames.size() && !m_hooks.empty(); ++i) {
                auto at = i ? callSite(frames[i]) : frames[0];
                auto next = std::ranges::upper_bound(m_hooks, at, {}, &Hook::begin);
                if (next != m_hooks.begin() && at < (next - 1)->end) {
                    ++(next - 1)->count;
                    ++m_hookSamples;
                    return;
                }
                if (m_symbols.inMainModule(m_symbols.find(at))) return;
            }
        }

        int child(int parent, int function) {
            auto key = static_cast<std::uint64_t>(parent) << 32 | static_cast<std::uint32_t>(function);
            auto [it, isNew] = m_children.try_emplace(key, static_cast<int>(m_nodes.size()));
            if (isNew) {
                Node node;
                node.function = function;
                node.next = m_nodes[static_cast<std::size_t>(parent)].first;
                m_nodes[static_cast<std::size_t>(parent)].first = it->second;
                m_nodes.push_back(node);
            }
            return it->second;
        }

        std::vector<Row> rows(std::uint32_t Totals::* field) const {
            std::vector<Row> out;
            for (auto const& [f, stats] : m_functions) {
                if (stats.*field) out.push_back({ f, stats.*field });
            }
            std::ranges::sort(out, [](Row a, Row b) {
                return a.count != b.count ? a.count > b.count : a.function < b.function;
            });
            return out;
        }

        void printTree(int index, int depth, double minPercent, std::string& out) const {
            auto const& node = m_nodes[static_cast<std::size_t>(index)];
            if (index) {
                char text[32];
                std::snprintf(text, sizeof(text), "%6.2f%% %6.2f%% ", percent(node.total), percent(node.self));
                out += text;
                out.append(static_cast<std::size_t>(depth), ' ');
                out += m_symbols.name(node.function) + '\n';
            }
            std::vector<int> children;
            for (int c = node.first; c >= 0; c = m_nodes[static_cast<std::size_t>(c)].next) {
                if (percent(m_nodes[static_cast<std::size_t>(c)].total) >= minPercent) children.push_back(c);
            }
            std::ranges::sort(children, std::greater {}, [&](int c) { return m_nodes[static_cast<std::size_t>(c)].total; });
            for (int c : children) printTree(c, depth + (index != 0), minPercent, out);
        }

        Symbols m_symbols;
        std::vector<Node> m_nodes;
        std::unordered_map<std::uint64_t, int> m_children;
        std::unordered_map<int, Totals> m_functions;
        std::unordered_map<std::uintptr_t, std::uint32_t> m_leaves;
        std::vector<Hook> m_hooks; // 주소순
        std::array<std::uint32_t, 32> m_cpus {};
        std::uint64_t m_samples = 0;
        std::uint32_t m_hookSamples = 0;
        std::vector<int> m_stack; // 안쪽 함수부터
    };
}

#endif
