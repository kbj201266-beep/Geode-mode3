#pragma once
// 시간이 많이 드는 게임 함수의 기계어를 글로 적는다. 결과가 똑같은 더 빠른 함수를 만들려면 원래 함수가
// 정확히 무엇을 하는지 알아야 하는데, 바인딩에는 주소만 있고 내용이 없는 함수가 많다.
// 게임/Geode에 의존하지 않는다 (tests/test_profile.cpp 로 검증).

#if defined(__linux__) // 안드로이드 포함

#include "Symbols.hpp"

#include <fcntl.h>
#include <unistd.h>
#include <algorithm>
#include <array>
#include <cinttypes>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <span>
#include <string>
#include <vector>

namespace gro {
    // 훅이 걸린 함수는 메모리에서 앞부분이 바뀌어 있으므로, 라이브러리 파일에서 원래 코드를 읽는다.
    class OriginalCode {
    public:
        OriginalCode() {
            auto file = std::fopen("/proc/self/maps", "re");
            if (!file) return;
            char line[1024];
            while (std::fgets(line, sizeof(line), file)) {
                unsigned long long begin = 0, end = 0, offset = 0;
                char access[5] = "", path[768] = "";
                auto got = std::sscanf(
                    line, "%llx-%llx %4s %llx %*s %*s %767[^\n]", &begin, &end, access, &offset, path
                );
                if (got != 5 || access[2] != 'x' || path[0] != '/') continue;
                m_maps.push_back({ static_cast<std::uintptr_t>(begin), static_cast<std::uintptr_t>(end), offset, path });
            }
            std::fclose(file);
        }

        // 읽을 수 없으면 비어 있다. 훅이 걸린 쪽은 매핑이 따로 갈라지므로 함수 하나가 여러 매핑에 걸칠 수 있다.
        std::vector<std::uint8_t> read(std::uintptr_t address, std::size_t size) const {
            std::vector<std::uint8_t> out(size);
            for (std::size_t done = 0; done < size;) {
                auto at = address + done;
                auto m = std::ranges::find_if(m_maps, [at](Map const& m) { return at >= m.begin && at < m.end; });
                if (m == m_maps.end()) return {};
                int file = open(m->path.c_str(), O_RDONLY | O_CLOEXEC);
                if (file < 0) return {};
                auto wanted = std::min<std::size_t>(size - done, m->end - at);
                auto got = pread(file, out.data() + done, wanted, static_cast<off_t>(m->offset + (at - m->begin)));
                close(file);
                if (got != static_cast<ssize_t>(wanted)) return {};
                done += wanted;
            }
            return out;
        }

    private:
        struct Map {
            std::uintptr_t begin, end;
            std::uint64_t offset;
            std::string path;
        };
        std::vector<Map> m_maps;
    };

    struct CodeReference {
        std::uint32_t at;       // 함수 시작부터의 위치
        std::uintptr_t target;
        std::uint32_t size;     // 읽는 바이트 수. 호출이면 0, 주소만 만들면 kUnknownSize
        static constexpr std::uint32_t kUnknownSize = 64;
    };

    // arm64 기계어에서 함수 바깥으로 나가는 호출과, ADRP로 만든 주소의 데이터 참조를 찾는다.
    // 위에서 아래로 한 번만 훑으므로 갈라지는 경로에서는 틀릴 수 있다. 무엇을 적어 둘지 고르는 데만 쓴다.
    inline std::vector<CodeReference> findReferences(std::span<std::uint8_t const> code, std::uintptr_t address) {
        std::vector<CodeReference> out;
        std::array<std::uintptr_t, 32> known {}; // 레지스터에 들어 있는 주소. 모르면 0.
        for (std::size_t i = 0; i + 4 <= code.size(); i += 4) {
            std::uint32_t w;
            std::memcpy(&w, code.data() + i, 4);
            auto at = static_cast<std::uint32_t>(i);
            auto pc = address + i;
            auto rd = w & 31, rn = w >> 5 & 31, imm12 = w >> 10 & 0xfff;
            auto group = w >> 25 & 15;
            if ((w & 0x7c000000) == 0x14000000) { // B, BL
                auto target = pc + static_cast<std::intptr_t>(static_cast<std::int32_t>(w << 6) >> 6) * 4;
                if (target < address || target >= address + code.size()) out.push_back({ at, target, 0 });
            }
            else if ((w & 0x9f000000) == 0x90000000) { // ADRP
                auto pages = static_cast<std::int32_t>((w >> 5 & 0x7ffff) << 13 | (w >> 29 & 3) << 11) >> 11;
                known[rd] = (pc & ~std::uintptr_t { 0xfff }) + static_cast<std::intptr_t>(pages) * 4096;
            }
            else if ((w & 0xffc00000) == 0x91000000) { // ADD Xd, Xn, #imm
                auto target = known[rn] ? known[rn] + imm12 : 0;
                if (target && rn != 31) out.push_back({ at, target, CodeReference::kUnknownSize });
                known[rd] = target;
            }
            else if ((group & 0b1110) == 0b1000 || (group & 0b0111) == 0b0101) { // 그 밖의 정수 연산
                known[rd] = 0;
            }
            else if ((group & 0b0101) == 0b0100) { // 메모리 읽기/쓰기
                bool vector = w >> 26 & 1;
                auto opc = w >> 22 & 3;
                bool load = vector ? opc & 1 : opc != 0;
                if ((w & 0x3b000000) == 0x39000000 && load && known[rn] && rn != 31) { // LDR [Xn, #imm]
                    auto shift = (w >> 30) + (vector && opc == 3 ? 4u : 0u);
                    out.push_back({ at, known[rn] + (static_cast<std::uintptr_t>(imm12) << shift), 1u << shift });
                }
                if (load && !vector) {
                    known[rd] = 0;
                    if ((w & 0x3a000000) == 0x28000000) known[w >> 10 & 31] = 0; // LDP의 두 번째 레지스터
                }
            }
            known[31] = 0;
        }
        return out;
    }

    class CodeDump {
    public:
        explicit CodeDump(Symbols& symbols) : m_symbols(symbols) {}

        // 함수의 기계어와 참조를 적는다. 그 함수가 부르는 게임 함수들의 번호를 calls에 더한다.
        std::string describe(int id, [[maybe_unused]] std::vector<int>& calls) {
            auto f = m_symbols.function(id);
            auto size = f.end - f.begin;
            if (!m_symbols.readable(f.module, f.begin, size)) return "";
            auto memory = std::span(reinterpret_cast<std::uint8_t const*>(f.begin), size);
            auto code = m_original.read(f.begin, size);
            std::size_t patched = 0; // 훅이 바꿔 놓은 바이트 수
            for (std::size_t i = 0; i < code.size(); ++i) patched += code[i] != memory[i];
            if (code.empty()) code.assign(memory.begin(), memory.end());

            auto out = format("fn %zx %zu patched %zu ", offset(f.module, f.begin), size, patched);
            out += f.symbol ? f.symbol : "-";
            out += "\ncode " + base64(code) + '\n';
#ifdef __aarch64__
            for (auto const& r : findReferences(code, f.begin)) {
                if (r.size == 0) {
                    out += format("%x call %zx ", r.at, offset(f.module, r.target)) + calledName(f.module, r.target, calls);
                }
                else {
                    auto bytes = std::min<std::size_t>(r.size, readableBytes(f.module, r.target, r.size));
                    if (!bytes) continue;
                    out += format("%x data %zx ", r.at, offset(f.module, r.target)) + hex(r.target, bytes);
                    if (auto variable = m_symbols.variableAt(r.target)) out += std::string(" in ") + variable;
                    if (r.size == sizeof(std::uintptr_t)) {
                        std::uintptr_t value;
                        std::memcpy(&value, reinterpret_cast<void const*>(r.target), sizeof(value));
                        out += pointee(value);
                    }
                }
                out += '\n';
            }
#endif
            return out;
        }

        // 가상 함수표: 칸마다 어느 함수가 들어 있는지
        std::string vtable(char const* symbol) {
            auto [begin, end] = m_symbols.variable(symbol);
            if (!begin || !m_symbols.readable(m_symbols.mainModule(), begin, end - begin)) return "";
            auto out = std::string("vtable ") + symbol + '\n';
            for (auto slot = begin; slot + sizeof(std::uintptr_t) <= end; slot += sizeof(std::uintptr_t)) {
                std::uintptr_t value;
                std::memcpy(&value, reinterpret_cast<void const*>(slot), sizeof(value));
                if (auto name = pointee(value); !name.empty()) out += format("%zx", static_cast<std::size_t>(slot - begin)) + name + '\n';
            }
            return out;
        }

    private:
        template <class... Args>
        static std::string format(char const* text, Args... args) {
            char out[160];
            std::snprintf(out, sizeof(out), text, args...);
            return out;
        }

        std::size_t offset(int module, std::uintptr_t address) const {
            return address - m_symbols.modules()[static_cast<std::size_t>(module)].base;
        }

        std::size_t readableBytes(int module, std::uintptr_t address, std::size_t wanted) const {
            while (wanted && !m_symbols.readable(module, address, wanted)) wanted /= 2;
            return wanted;
        }

        // " -> 이름". 함수의 시작 주소나 게임의 변수가 아니면 비어 있다.
        std::string pointee(std::uintptr_t value) {
            if (auto variable = m_symbols.variableAt(value)) return std::string(" -> ") + variable;
            value = Symbols::codeAddress(value);
            auto const& f = m_symbols.function(m_symbols.find(value));
            return f.symbol && f.begin == value ? std::string(" -> ") + f.symbol : "";
        }

        std::string calledName(int module, std::uintptr_t target, std::vector<int>& calls) {
            int id = m_symbols.find(target);
            if (auto const& f = m_symbols.function(id); f.symbol && f.begin == target) {
                calls.push_back(id);
                return f.symbol;
            }
            // 다른 라이브러리의 함수는 PLT를 거친다: ADRP X16 / LDR X17, [X16, #imm] / ADD X16 / BR X17
            std::uint32_t w[5] {};
            if (m_symbols.readable(module, target, sizeof(w))) {
                std::memcpy(w, reinterpret_cast<void const*>(target), sizeof(w));
                auto refs = findReferences({ reinterpret_cast<std::uint8_t const*>(w), sizeof(w) }, target);
                for (auto const& r : refs) {
                    if (r.size != sizeof(std::uintptr_t) || !m_symbols.readable(module, r.target, r.size)) continue;
                    std::uintptr_t value;
                    std::memcpy(&value, reinterpret_cast<void const*>(r.target), sizeof(value));
                    if (auto name = pointee(value); !name.empty()) return "plt" + name;
                    if (int other = m_symbols.find(value)) return "plt -> " + m_symbols.name(other);
                }
            }
            if (id) calls.push_back(id);
            return "?";
        }

        static std::string hex(std::uintptr_t address, std::size_t size) {
            std::string out;
            auto p = reinterpret_cast<std::uint8_t const*>(address);
            for (std::size_t i = 0; i < size; ++i) out += format("%02x", p[i]);
            return out;
        }

        static std::string base64(std::span<std::uint8_t const> data) {
            constexpr char kDigits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
            std::string out;
            out.reserve(data.size() * 4 / 3 + 4);
            for (std::size_t i = 0; i < data.size(); i += 3) {
                std::uint32_t v = 0;
                auto n = std::min<std::size_t>(3, data.size() - i);
                for (std::size_t k = 0; k < 3; ++k) v = v << 8 | (k < n ? data[i + k] : 0u);
                for (std::size_t k = 0; k < 4; ++k) out += k <= n ? kDigits[v >> (18 - 6 * k) & 63] : '=';
            }
            return out;
        }

        Symbols& m_symbols;
        OriginalCode m_original;
    };
}

#endif
