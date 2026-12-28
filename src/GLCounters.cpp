#include "GLCounters.hpp"

#include <Geode/platform/cplatform.h>

#ifdef GEODE_IS_WINDOWS

#include <Geode/Geode.hpp>
#include <cstring>
#include <utility>

using namespace geode::prelude;

namespace {
    gro::GLFrame s_frame;
    std::vector<std::string> s_status;
    bool s_drawAvailable = false;

    // 모듈마다 원래 포인터가 다를 수 있으므로(다른 모드가 먼저 바꾼 경우) 모듈별로 보관한다.
    // 0: libcocos2d.dll, 1: GeometryDash.exe
    using DrawElementsFn = void(APIENTRY*)(GLenum, GLsizei, GLenum, GLvoid const*);
    using DrawArraysFn = void(APIENTRY*)(GLenum, GLint, GLsizei);
    using BindTextureFn = void(APIENTRY*)(GLenum, GLuint);

    template <int M> DrawElementsFn s_drawElements = nullptr;
    template <int M> DrawArraysFn s_drawArrays = nullptr;
    template <int M> BindTextureFn s_bindTexture = nullptr;

    template <int M>
    void APIENTRY drawElementsHook(GLenum mode, GLsizei count, GLenum type, GLvoid const* indices) {
        ++s_frame.drawCalls;
        s_frame.vertices += static_cast<std::uint64_t>(count);
        s_drawElements<M>(mode, count, type, indices);
    }
    template <int M>
    void APIENTRY drawArraysHook(GLenum mode, GLint first, GLsizei count) {
        ++s_frame.drawCalls;
        s_frame.vertices += static_cast<std::uint64_t>(count);
        s_drawArrays<M>(mode, first, count);
    }
    template <int M>
    void APIENTRY bindTextureHook(GLenum target, GLuint texture) {
        ++s_frame.textureBinds;
        s_bindTexture<M>(target, texture);
    }

    PFNGLBUFFERDATAPROC s_bufferData = nullptr;
    PFNGLBUFFERSUBDATAPROC s_bufferSubData = nullptr;
    PFNGLUSEPROGRAMPROC s_useProgram = nullptr;

    void GLAPIENTRY bufferDataHook(GLenum target, GLsizeiptr size, void const* data, GLenum usage) {
        if (data) {
            ++s_frame.uploads;
            s_frame.uploadBytes += static_cast<std::uint64_t>(size);
        }
        s_bufferData(target, size, data, usage);
    }
    void GLAPIENTRY bufferSubDataHook(GLenum target, GLintptr offset, GLsizeiptr size, void const* data) {
        ++s_frame.uploads;
        s_frame.uploadBytes += static_cast<std::uint64_t>(size);
        s_bufferSubData(target, offset, size, data);
    }
    void GLAPIENTRY useProgramHook(GLuint program) {
        ++s_frame.programBinds;
        s_useProgram(program);
    }

    // module이 dll에서 import한 function의 IAT 항목. 없으면 nullptr.
    void** findImport(HMODULE module, char const* dll, char const* function) {
        auto base = reinterpret_cast<std::uint8_t*>(module);
        auto dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
        if (dos->e_magic != IMAGE_DOS_SIGNATURE) return nullptr;
        auto nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE) return nullptr;
        auto const& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
        if (!dir.VirtualAddress || !dir.Size) return nullptr;

        for (auto desc = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + dir.VirtualAddress); desc->Name; ++desc) {
            if (_stricmp(reinterpret_cast<char const*>(base + desc->Name), dll) != 0) continue;
            if (!desc->OriginalFirstThunk) continue; // 이름 테이블이 없으면 식별할 수 없다
            auto names = reinterpret_cast<IMAGE_THUNK_DATA*>(base + desc->OriginalFirstThunk);
            auto slots = reinterpret_cast<IMAGE_THUNK_DATA*>(base + desc->FirstThunk);
            for (; names->u1.AddressOfData; ++names, ++slots) {
                if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)) continue;
                auto entry = reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(base + names->u1.AddressOfData);
                if (std::strcmp(reinterpret_cast<char const*>(entry->Name), function) == 0) {
                    return reinterpret_cast<void**>(&slots->u1.Function);
                }
            }
        }
        return nullptr;
    }

    template <class Fn>
    bool patchImport(HMODULE module, char const* moduleName, char const* function, Fn& original, Fn hook) {
        void** slot = module ? findImport(module, "OPENGL32.dll", function) : nullptr;
        DWORD old = 0;
        if (!slot || !VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &old)) {
            s_status.push_back(fmt::format("{}: not available in {}", function, moduleName));
            return false;
        }
        original = reinterpret_cast<Fn>(*slot);
        *slot = reinterpret_cast<void*>(hook);
        VirtualProtect(slot, sizeof(void*), old, &old);
        s_status.push_back(fmt::format("{}: counting in {}", function, moduleName));
        return true;
    }

    template <int M>
    bool patchModule(HMODULE module, char const* name) {
        // 하나라도 잡히면 그 모듈의 해당 종류는 셀 수 있다. 둘 다 호출되어야 하므로 | 를 쓴다.
        bool draws = patchImport(module, name, "glDrawElements", s_drawElements<M>, &drawElementsHook<M>)
            | patchImport(module, name, "glDrawArrays", s_drawArrays<M>, &drawArraysHook<M>);
        patchImport(module, name, "glBindTexture", s_bindTexture<M>, &bindTextureHook<M>);
        return draws;
    }

    template <class Fn>
    void replaceGlew(char const* name, Fn& pointer, Fn& original, Fn hook) {
        if (!pointer) {
            s_status.push_back(fmt::format("{}: not available in glew32.dll", name));
            return;
        }
        original = std::exchange(pointer, hook);
        s_status.push_back(fmt::format("{}: counting", name));
    }
}

namespace gro::glcount {
    void install() {
        if (!s_status.empty()) return;
        s_drawAvailable = patchModule<0>(GetModuleHandleW(L"libcocos2d.dll"), "libcocos2d.dll");
        patchModule<1>(GetModuleHandleW(nullptr), "GeometryDash.exe");
        replaceGlew("glBufferData", __glewBufferData, s_bufferData, &bufferDataHook);
        replaceGlew("glBufferSubData", __glewBufferSubData, s_bufferSubData, &bufferSubDataHook);
        replaceGlew("glUseProgram", __glewUseProgram, s_useProgram, &useProgramHook);
        for (auto const& line : s_status) log::info("GL counter {}", line);
    }

    GLFrame takeFrame() { return std::exchange(s_frame, {}); }
    std::vector<std::string> const& status() { return s_status; }
    bool drawCallsAvailable() { return s_drawAvailable; }
}

#else

// 안드로이드에는 import table이 없다. 호출 수는 프로파일의 CCTextureAtlas::drawNumberOfQuads 횟수로 본다.
namespace gro::glcount {
    void install() {}
    GLFrame takeFrame() { return {}; }
    std::vector<std::string> const& status() {
        static std::vector<std::string> const s { "GL counters are only available on Windows" };
        return s;
    }
    bool drawCallsAvailable() { return false; }
}

#endif
