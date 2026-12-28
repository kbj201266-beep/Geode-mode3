#pragma once
// 위험할 수 있는 구간에 들어가 있는 동안만 파일에 표시를 남긴다. 그 안에서 게임이 죽으면 표시가 남아
// 다음 실행에서 해당 기능을 끌 수 있다. 메모리 맵을 쓰므로 프레임마다 켜고 꺼도 디스크를 기다리지 않는다.

#include <Geode/platform/cplatform.h>
#include <atomic>
#include <string>

#ifdef GEODE_IS_WINDOWS
    #include <Geode/utils/string.hpp>
    #include <Windows.h>
#else
    #include <fcntl.h>
    #include <sys/mman.h>
    #include <unistd.h>
#endif

namespace gro {
    class CrashFlag {
    public:
        enum Value : unsigned char { Idle = 0, Inside = 1, Blocked = 2 };

        // 지난 실행이 구간 안에서 죽었으면 Blocked로 바뀐 채 열린다
        void open(std::string const& path) {
            if (m_byte) return;
#ifdef GEODE_IS_WINDOWS
            auto file = CreateFileW(
                geode::utils::string::utf8ToWide(path).c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr
            );
            if (file == INVALID_HANDLE_VALUE) return;
            if (auto map = CreateFileMappingW(file, nullptr, PAGE_READWRITE, 0, 1, nullptr)) {
                m_byte = static_cast<unsigned char*>(MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, 1));
                CloseHandle(map);
            }
            CloseHandle(file);
#else
            int file = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
            if (file < 0) return;
            if (ftruncate(file, 1) == 0) {
                void* view = mmap(nullptr, 1, PROT_READ | PROT_WRITE, MAP_SHARED, file, 0);
                if (view != MAP_FAILED) m_byte = static_cast<unsigned char*>(view);
            }
            close(file);
#endif
            if (m_byte && *m_byte != Idle) set(Blocked);
        }

        bool blocked() const { return m_byte && *m_byte == Blocked; }

        void set(Value v) {
            if (m_byte) std::atomic_ref<unsigned char>(*m_byte).store(v, std::memory_order_seq_cst);
        }

    private:
        unsigned char* m_byte = nullptr; // 프로세스가 끝날 때까지 유지한다
    };
}
