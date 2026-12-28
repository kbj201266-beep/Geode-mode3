#pragma once
// 드로우콜/업로드 계수기. 프로파일 모드에서만 설치한다.
//
// glDrawElements 등 OpenGL 1.1 함수는 바인딩에 없는 opengl32.dll 함수이므로, 함수 본문을
// 고치는 대신 libcocos2d.dll 과 GeometryDash.exe 의 import table 항목만 바꾼다.
// glBufferData 등은 게임이 쓰는 glew32.dll 이 export 하는 함수 포인터를 바꾼다.

#include <cstdint>
#include <string>
#include <vector>

namespace gro {
    struct GLFrame {
        std::uint64_t drawCalls = 0;
        std::uint64_t vertices = 0; // glDrawElements의 인덱스 수 + glDrawArrays의 정점 수
        std::uint64_t textureBinds = 0;
        std::uint64_t programBinds = 0;
        std::uint64_t uploads = 0;
        std::uint64_t uploadBytes = 0;
    };

    namespace glcount {
        // 게임이 GL 초기화를 끝낸 뒤 메인 스레드에서 한 번 부른다.
        void install();
        GLFrame takeFrame();
        // 설치 결과("glDrawElements: libcocos2d.dll" 등). 실패한 항목도 그대로 남긴다.
        std::vector<std::string> const& status();
        bool drawCallsAvailable();
    }
}
