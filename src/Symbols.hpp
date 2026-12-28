#pragma once
// 코드 주소가 어느 함수인지 찾는다. 메모리에 올라온 ELF 파일들의 동적 심볼 표를 직접 읽는다.
// dladdr는 부를 때마다 심볼 수만 개를 훑으므로 표본이 많으면 쓸 수 없다.
// 게임/Geode에 의존하지 않는다 (tests/test_profile.cpp 로 검증).

#if defined(__linux__) // 안드로이드 포함

#include <cxxabi.h>
#include <elf.h>
#include <link.h>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace gro {
    class Symbols {
    public:
        struct Range {
            std::uintptr_t begin, end;
        };
        struct Module {
            std::string name; // 경로를 뺀 파일 이름
            std::uintptr_t base = 0;
            std::vector<Range> ranges; // 읽어도 되는 구간
        };
        struct Function {
            std::uintptr_t begin = 0, end = 0;
            char const* symbol = nullptr; // 이름이 없는 구간이면 nullptr
            int module = -1;
        };

        // mainAddress가 들어 있는 파일(게임)은 이름 없는 구간도 따로따로 구분한다.
        // 다른 파일의 이름 없는 코드는 파일마다 하나로 묶는다.
        explicit Symbols(std::uintptr_t mainAddress) : m_mainAddress(mainAddress) {
            m_functions.push_back({}); // 0번: 코드가 아닌 주소
            dl_iterate_phdr([](dl_phdr_info* info, std::size_t, void* self) {
                static_cast<Symbols*>(self)->addModule(*info);
                return 0;
            }, this);
            std::ranges::sort(m_code, {}, &Code::begin);
            addOtherCode();
        }

        // 주소가 들어 있는 함수의 번호. 같은 함수면 항상 같은 번호이고, 코드가 아닌 주소면 0이다.
        int find(std::uintptr_t pc) {
            auto [it, isNew] = m_cache.try_emplace(pc, 0);
            if (isNew) it->second = lookUp(pc);
            return it->second;
        }

        Function const& function(int id) const { return m_functions[static_cast<std::size_t>(id)]; }
        std::vector<Module> const& modules() const { return m_modules; }
        // 없으면 -1
        int mainModule() const { return m_main; }
        bool inMainModule(int id) const { return m_main >= 0 && function(id).module == m_main; }

        // 게임이 내보낸 변수(가상 함수표 등)의 위치. 없으면 { 0, 0 }.
        Range variable(std::string_view symbol) {
            for (auto const& v : variables()) {
                if (symbol == v.symbol) return { v.begin, v.end };
            }
            return {};
        }
        // 주소가 들어 있는 게임 변수의 이름. 없으면 nullptr.
        char const* variableAt(std::uintptr_t address) {
            auto const& all = variables();
            auto next = std::ranges::upper_bound(all, address, {}, &Entry::begin);
            return next != all.begin() && address < (next - 1)->end ? (next - 1)->symbol : nullptr;
        }

        // 화면에 보여 줄 이름. 인자와 템플릿 인자는 뺀다.
        std::string name(int id) const {
            auto const& f = function(id);
            if (f.module < 0) return "(unknown)";
            auto const& module = m_modules[static_cast<std::size_t>(f.module)];
            if (!f.symbol) {
                if (f.module != m_main) return module.name;
                char text[40];
                std::snprintf(text, sizeof(text), "+0x%zx", static_cast<std::size_t>(f.begin - module.base));
                return module.name + text;
            }
            auto text = shorten(demangle(f.symbol));
            return f.module == m_main ? text : module.name + ": " + text;
        }

        // [base+오프셋]을 읽어도 되는 주소인지
        bool readable(int module, std::uintptr_t address, std::size_t size) const {
            if (module < 0) return false;
            for (auto const& r : m_modules[static_cast<std::size_t>(module)].ranges) {
                if (address >= r.begin && address < r.end) return size <= r.end - address;
            }
            return false;
        }

        // 함수 포인터가 가리키는 실제 주소. 32비트 ARM의 Thumb 함수는 맨 아래 비트가 1로 표시된다.
        static constexpr std::uintptr_t codeAddress(std::uintptr_t pointer) {
#ifdef __arm__
            return pointer & ~std::uintptr_t { 1 };
#else
            return pointer;
#endif
        }

        static std::string demangle(char const* symbol) {
            int status = 0;
            char* text = abi::__cxa_demangle(symbol, nullptr, nullptr, &status);
            std::string out = status == 0 && text ? text : symbol;
            std::free(text);
            return out;
        }

        // "std::__ndk1::vector<int>::push_back(int const&)" -> "std::vector::push_back"
        static std::string shorten(std::string_view full) {
            constexpr std::string_view kAnonymous = "(anonymous namespace)";
            std::string out;
            int depth = 0; // 템플릿 인자 안쪽 깊이
            for (std::size_t i = 0; i < full.size(); ++i) {
                char c = full[i];
                if (depth == 0 && full.substr(i).starts_with(kAnonymous)) {
                    out += "anon";
                    i += kAnonymous.size() - 1;
                }
                else if (depth == 0 && out.ends_with("operator")) { // operator<, operator() 등의 기호는 이름의 일부다
                    out += full.substr(i, std::max<std::size_t>(full.find('(', i + 1), i) - i);
                    break;
                }
                else if (c == '(' && depth == 0) break;
                else if (c == '<') ++depth;
                else if (c == '>') --depth;
                else if (depth == 0) out += c;
            }
            for (std::string_view part : { "__ndk1::", "__1::", "cocos2d::" }) {
                for (auto at = out.find(part); at != std::string::npos; at = out.find(part)) out.erase(at, part.size());
            }
            // 템플릿 함수는 이름 앞에 반환형이 붙는다: "void foo" -> "foo"
            bool keep = out.find("operator") != std::string::npos || out.find(" thunk to ") != std::string::npos;
            if (auto space = out.rfind(' '); space != std::string::npos && !keep) out.erase(0, space + 1);
            return out;
        }

    private:
        struct Code {
            std::uintptr_t begin, end;
            int module;
        };
        struct Entry {
            std::uintptr_t begin, end;
            char const* symbol;
        };
        struct Table {
            ElfW(Dyn) const* dynamic = nullptr;
            ElfW(Sym) const* symbols = nullptr;
            char const* strings = nullptr;
            std::size_t count = 0;
            bool sorted = false;
            std::vector<Entry> functions; // 주소순, 서로 겹치지 않는다
        };

        void addModule(dl_phdr_info const& info) {
            Module module;
            std::string_view path = info.dlpi_name ? info.dlpi_name : "";
            module.name = path.substr(path.find_last_of('/') + 1);
            if (module.name.empty()) module.name = m_modules.empty() ? "(app)" : "(unnamed)";
            module.base = info.dlpi_addr;
            Table table;
            int index = static_cast<int>(m_modules.size());
            for (int i = 0; i < info.dlpi_phnum; ++i) {
                auto const& p = info.dlpi_phdr[i];
                std::uintptr_t begin = info.dlpi_addr + p.p_vaddr;
                if (p.p_type == PT_DYNAMIC) table.dynamic = reinterpret_cast<ElfW(Dyn) const*>(begin);
                if (p.p_type != PT_LOAD) continue;
                auto end = begin + p.p_memsz;
                if (p.p_flags & PF_R) module.ranges.push_back({ begin, end });
                if (p.p_flags & PF_X) m_code.push_back({ begin, end, index });
                if (m_mainAddress >= begin && m_mainAddress < end) m_main = index;
            }
            m_modules.push_back(std::move(module));
            m_tables.push_back(std::move(table));
        }

        // 로더가 모르는 실행 코드. 모드의 훅이 만든 코드는 이름 없는 메모리에 있고, 자바 코드는 따로 매핑된 파일에 있다.
        void addOtherCode() {
            auto known = m_code; // 주소순
            auto file = std::fopen("/proc/self/maps", "re");
            if (!file) return;
            char line[1024];
            while (std::fgets(line, sizeof(line), file)) {
                unsigned long long begin = 0, end = 0;
                char access[5] = "", path[512] = "";
                if (std::sscanf(line, "%llx-%llx %4s %*s %*s %*s %511[^\n]", &begin, &end, access, path) < 3) continue;
                if (access[2] != 'x') continue;
                auto at = std::ranges::upper_bound(known, static_cast<std::uintptr_t>(begin), {}, &Code::begin);
                if (at != known.end() && at->begin < end) continue;
                if (at != known.begin() && begin < (at - 1)->end) continue;
                std::string_view name = path;
                name = name.substr(name.find_last_of('/') + 1);
                if (name.empty() || name.starts_with("[anon")) name = "(hook code)";
                auto module = std::ranges::find(m_modules, name, &Module::name);
                if (module == m_modules.end()) {
                    m_modules.push_back({ std::string(name), static_cast<std::uintptr_t>(begin), {} });
                    m_tables.push_back({});
                    module = m_modules.end() - 1;
                }
                m_code.push_back({
                    static_cast<std::uintptr_t>(begin), static_cast<std::uintptr_t>(end),
                    static_cast<int>(module - m_modules.begin()),
                });
            }
            std::fclose(file);
            std::ranges::sort(m_code, {}, &Code::begin);
        }

        void readTable(int index) {
            auto& table = m_tables[static_cast<std::size_t>(index)];
            auto base = m_modules[static_cast<std::size_t>(index)].base;
            if (table.symbols || !table.dynamic) return;
            // glibc는 이 값들을 실제 주소로 바꿔 두고, 안드로이드의 로더는 파일에 있던 값을 그대로 둔다
            auto pointer = [base](ElfW(Dyn) const* d) {
                std::uintptr_t p = d->d_un.d_ptr;
                return p < base ? p + base : p;
            };
            std::uint32_t const* sysv = nullptr;
            std::uint32_t const* gnu = nullptr;
            for (auto d = table.dynamic; d->d_tag != DT_NULL; ++d) {
                if (d->d_tag == DT_SYMTAB) table.symbols = reinterpret_cast<ElfW(Sym) const*>(pointer(d));
                else if (d->d_tag == DT_STRTAB) table.strings = reinterpret_cast<char const*>(pointer(d));
                else if (d->d_tag == DT_HASH) sysv = reinterpret_cast<std::uint32_t const*>(pointer(d));
                else if (d->d_tag == DT_GNU_HASH) gnu = reinterpret_cast<std::uint32_t const*>(pointer(d));
            }
            if (!table.symbols || !table.strings) return;
            if (gnu) table.count = countGnu(gnu);
            else if (sysv) table.count = sysv[1];
        }

        static std::size_t countGnu(std::uint32_t const* hash) {
            std::uint32_t buckets = hash[0], first = hash[1], bloom = hash[2];
            auto bucket = hash + 4 + bloom * (sizeof(ElfW(Addr)) / 4);
            auto chain = bucket + buckets;
            std::uint32_t last = 0;
            for (std::uint32_t i = 0; i < buckets; ++i) last = std::max(last, bucket[i]);
            if (last < first) return first;
            while (!(chain[last - first] & 1)) ++last;
            return last + 1;
        }

        // 종류가 type인 심볼을 주소순으로. 같은 주소에 이름이 여러 개면 하나만 남긴다.
        std::vector<Entry> entries(int index, int type) {
            readTable(index);
            auto const& table = m_tables[static_cast<std::size_t>(index)];
            auto base = m_modules[static_cast<std::size_t>(index)].base;
            std::vector<Entry> out;
            for (std::size_t i = 0; i < table.count; ++i) {
                auto const& s = table.symbols[i];
                if (ELF32_ST_TYPE(s.st_info) != type || s.st_shndx == SHN_UNDEF || !s.st_size) continue;
                std::uintptr_t begin = base + s.st_value;
                if (type == STT_FUNC) begin = codeAddress(begin);
                out.push_back({ begin, begin + s.st_size, table.strings + s.st_name });
            }
            std::ranges::sort(out, [](Entry const& a, Entry const& b) {
                return a.begin != b.begin ? a.begin < b.begin : a.end > b.end;
            });
            auto same = std::ranges::unique(out, {}, &Entry::begin);
            out.erase(same.begin(), same.end());
            for (std::size_t i = 0; i + 1 < out.size(); ++i) out[i].end = std::min(out[i].end, out[i + 1].begin);
            return out;
        }

        std::vector<Entry> const& variables() {
            if (m_variables.empty() && m_main >= 0) m_variables = entries(m_main, STT_OBJECT);
            return m_variables;
        }

        int lookUp(std::uintptr_t pc) {
            pc = codeAddress(pc);
            auto code = std::ranges::upper_bound(m_code, pc, {}, &Code::begin);
            if (code == m_code.begin() || pc >= (--code)->end) return 0;
            int index = code->module;
            auto& table = m_tables[static_cast<std::size_t>(index)];
            if (!table.sorted) {
                table.sorted = true;
                table.functions = entries(index, STT_FUNC);
            }
            auto const& known = table.functions;
            auto next = std::ranges::upper_bound(known, pc, {}, &Entry::begin);
            Function f { code->begin, code->end, nullptr, index };
            if (next != known.begin()) {
                auto const& e = *(next - 1);
                if (pc < e.end) f = { e.begin, e.end, e.symbol, index };
                else f.begin = std::max(f.begin, e.end);
            }
            if (!f.symbol) {
                if (index != m_main) f = { m_modules[static_cast<std::size_t>(index)].base, 0, nullptr, index };
                else if (next != known.end()) f.end = std::min(f.end, next->begin);
            }
            auto [it, isNew] = m_ids.try_emplace(f.begin, static_cast<int>(m_functions.size()));
            if (isNew) m_functions.push_back(f);
            return it->second;
        }

        std::uintptr_t m_mainAddress;
        int m_main = -1;
        std::vector<Module> m_modules;
        std::vector<Table> m_tables;
        std::vector<Code> m_code;
        std::vector<Entry> m_variables;
        std::vector<Function> m_functions;
        std::unordered_map<std::uintptr_t, int> m_ids;   // 함수 시작 주소 -> 번호
        std::unordered_map<std::uintptr_t, int> m_cache; // 본 적 있는 주소 -> 번호
    };
}

#endif
