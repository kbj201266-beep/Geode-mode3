# Render Optimizer

Geometry Dash 2.2091 (Windows 64비트, 안드로이드 32/64비트) / Geode v6.2.0용 모드입니다.
스프라이트 전송 비용을 줄이는 최적화와, 효과를 직접 확인할 수 있는 프로파일러·벤치마크가 들어 있습니다.
물리, 판정, 입력, TPS는 바꾸지 않습니다.

> **현재 상태:** 안드로이드 폰에서 v0.8.0으로 Amethyst를 재 보니 가장 무거운 구간이 16 FPS(프레임당 64.5ms)였고 대부분 CPU 시간이었습니다.
> 그중 절반쯤은 오브젝트를 움직이는 함수에서, 47%쯤은 **다른 모드가 바꾼 게임 함수**를 거치는 데서 나왔습니다.
> v0.9.0은 이 두 가지를 줄입니다. 결과가 원본과 같다는 것은 아래의 시험으로 확인했지만, **폰에서 얼마나 빨라지는지는 아직 재지 않았습니다.**

## 최적화

모두 기본으로 켜져 있습니다. 화면에 나오는 그림은 바꾸지 않습니다(이펙트 삭제, 해상도 저하 없음).

| 설정 | 하는 일 |
|---|---|
| `Skip Invisible Sprites` | 완전히 투명하거나, 숨겨졌거나, 화면 밖에 있는 스프라이트와 파티클을 GPU로 보내지 않음. 묶음 전체가 안 보이면 드로우콜도 없앰 |
| `Multi-Core Sprites` | 스프라이트 192개 이상인 배치의 위치·회전 계산을 여러 CPU 코어로 나눔 |
| `Faster Layer Sorting` | 오브젝트가 한꺼번에 화면에 들어올 때의 레이어 정렬을 빠르게 함 |
| `Smart Uploads` | 내용이 그대로인 스프라이트 묶음은 다시 보내지 않고, 바뀐 것은 새 버퍼에 써서 GPU를 기다리지 않게 함. 파티클은 실제로 그릴 때만 보냄 |
| `Faster Mod Hooks` | (안드로이드 64비트) 다른 모드가 바꾼 게임 함수를 부를 때마다 드는 비용을 줄임 |
| `Faster Moving Objects` | (안드로이드) 곧 움직일 오브젝트를 CPU 캐시에 미리 올려 메모리를 기다리는 시간을 줄임 |
| `Use Fast Cores` | (안드로이드) 게임 스레드를 빠른 코어에 두고 우선순위를 올림 |
| `Performance Hint` | (안드로이드 13 이상) 프레임당 CPU 시간을 시스템에 알려 클럭을 맞추게 함 |

- `Multi-Core Sprites`(작은 배치와 큰 배치 따로), `Faster Moving Objects`, 새 버퍼 사용 여부는 켠 프레임과 끈 프레임을
  번갈아 재고 **3% 이상 빠를 때만** 씁니다.
- `Faster Mod Hooks`는 Geode(TulipHook)가 훅마다 실행하는 준비 코드를 같은 일을 하는 빠른 코드로 바꿉니다. 어떤 모드가 어떤 순서로
  불리는지는 그대로입니다. 게임을 켤 때마다 원래 코드와 결과가 같은지 확인하고, 아는 모양이 아니거나 하나라도 다르면 바꾸지 않습니다.
- `Faster Moving Objects`는 캐시에 힌트만 줍니다. 위치 계산은 게임의 원래 코드가 합니다.
- `Multi-Core Sprites`는 게임 코드를 여러 스레드에서 부릅니다. 같은 함수를 바꾸는 다른 모드가 있으면 쓰지 않고,
  그 구간에서 게임이 죽으면 다음 실행부터 스스로 꺼집니다. 설정을 껐다 켜고 재시작하면 다시 시도합니다.
- `Faster Layer Sorting`은 자식의 배열 번호를 따로 기억하는 노드(`m_bUseChildIndex`)에는 쓰지 않습니다.
  v0.4.0은 이 번호를 어긋나게 만들 수 있었고, 그러면 나중에 다른 오브젝트가 지워져 튕길 수 있습니다.
- `Smart Uploads`가 안드로이드에서 새로 받는 버퍼는 프레임당 4MB까지입니다.
- `Enable Optimizations`를 끄고 재시작하면 최적화 훅이 아예 설치되지 않습니다. 문제가 생겼을 때의 안전 모드이자 비교용 원본입니다.

## 파티클 양

`Particle Amount (%)`를 낮추면 레벨에서 새로 나오는 파티클이 줄어 CPU와 GPU를 덜 씁니다. 기본값 100%는 원본 그대로이고,
게임 도중에 바꿔도 바로 적용됩니다. 낮추면 벤치마크 결과의 `comparable`이 `false`가 됩니다.

v0.5.0에 있던 `Level Resolution`은 화면이 나오지 않는 문제가 보고되어 v0.6.0에서 없앴습니다.

## CPU 시간이 어디에 드는지 찾기 (안드로이드)

일시정지 메뉴의 `Stats`를 켜고 레벨을 하면 시간을 많이 쓰는 게임 함수가 화면에 나옵니다. 1초에 250번쯤 지금 실행 중인 함수를
확인하는 방식이라 게임은 거의 느려지지 않고, `Stats`를 끄면 확인도 멈춥니다. 32비트 버전에서는 바로 위 호출자까지만 알 수 있습니다.

`changes made by mods`는 다른 모드가 바꾼 함수 때문에 쓴 시간과, 어느 함수를 어느 모드가 바꿨는지입니다.

15초 넘게 하고 일시정지하면 `Download/render-optimizer-report.txt`가 저장됩니다. 저장할 수 없으면 모드 저장 폴더에 두고 위치를 알려 줍니다.

- 들어 있는 것: 기기·칩·안드로이드 버전, 코어 속도, 설치된 모드 목록, 레벨 ID와 오브젝트 수, 함수별 시간,
  시간이 많이 드는 게임 함수의 기계어
- 들어 있지 않은 것: 계정, 이름, 세이브 데이터. 인터넷으로 보내지도 않습니다.

기계어를 적는 이유는 결과가 똑같은 더 빠른 함수를 만들려면 원래 함수가 정확히 무엇을 하는지 알아야 하기 때문입니다.
컴퓨터에서는 `tools/read_report.py`로 읽을 수 있습니다.

## 튕겼을 때

안드로이드 11 이상에서는 레벨 안에서 게임이 꺼지면 다음 실행 때 시스템이 기록한 이유를 메인 화면에 보여 줍니다.

- **out of memory**: 메모리 부족. 게임의 그래픽 설정에서 Texture Quality를 낮추세요. `Stats`에 현재 메모리가 나옵니다.
- **crashed**: 첫 번째에는 `Multi-Core Sprites`, `Faster Layer Sorting`, `Faster Mod Hooks`, `Faster Moving Objects`를,
  또 튕기면 그리기를 바꾸는 기능을 모두 끕니다.
  다 꺼진 상태에서도 튕기면 원인은 다른 곳일 가능성이 큽니다.

`Enable Optimizations`나 위의 설정 중 하나를 껐다 켜고 재시작하거나 모드를 업데이트하면 모두 다시 켜집니다.

## 검증한 것

- `tests/test_gl.cpp`: 안 보이는 쿼드를 빼고 바뀐 것만 보낸 그림이 원본 방식과 픽셀까지 같은지 실제 OpenGL ES로 비교.
  스프라이트 추가·제거, 깜빡임, 카메라 이동, 버퍼 재생성 등을 무작위로 섞음
- `tests/test_profile.cpp`: 표본의 비율이 실제로 쓴 시간과 같은지, 함수 이름과 기계어를 제대로 읽는지.
  x86, arm64, arm32에서 실행
- `tests/test_hooks.cpp`: `Faster Mod Hooks`를 실제 TulipHook 3.1.17과 비교. 여러 훅의 순서, 인자와 반환값, 깊은 재귀, 다른 스레드,
  실행 중에 훅을 더하고 빼는 경우가 모두 원래와 같은지. arm64 에뮬레이터(qemu)에서 실행
- `tests/test_core.cpp`: 정렬 결과가 원본의 삽입 정렬과 같은지, 스레드 풀이 빠뜨리거나 겹치지 않는지 등

`test_hooks.cpp`는 [TulipHook](https://github.com/geode-sdk/TulipHook) v3.1.17을 안드로이드용 정적 라이브러리로 먼저 빌드해야 합니다.

```
cmake -S TulipHook -B tulip -DCMAKE_TOOLCHAIN_FILE=$NDK/build/cmake/android.toolchain.cmake \
    -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-23 -DCMAKE_BUILD_TYPE=Release -DTULIP_DONT_BUILD_TESTS=ON
cmake --build tulip
aarch64-linux-android23-clang++ -std=c++23 -O2 -static -I<TulipHook/include> -I<TulipHook/include/tulip> -I<geode-sdk/result의 include> \
    tests/test_hooks.cpp <libTulipHook.a> <libdobby.a> -o test_hooks
qemu-aarch64-static ./test_hooks
```

나머지 시험을 빌드하는 명령은 각 파일의 첫머리에 있습니다.

정렬을 미리 하고 배치 계산을 나누는 아이디어는 [AlgebraDash](https://github.com/cgytrus/AlgebraDash)(MIT)를 참고했으며, 코드는 가져오지 않았습니다.

## 빌드

### GitHub에서 자동 빌드 (PC 불필요)

`.github/workflows/build.yml`이 Geode 공식 액션으로 Windows, 안드로이드 32/64비트를 빌드합니다.

1. 저장소에 소스 zip(`render-optimizer-v*.zip`) 또는 압축을 푼 소스 파일을 올립니다. 둘 다 있으면 zip을 씁니다.
2. `.github/workflows/build.yml`을 추가합니다. 추가하면 바로 빌드가 시작됩니다.
3. **Actions** 탭의 완료된 실행에서 **Build Output**을 받아 압축을 풀면 `.geode` 파일이 나옵니다.

### 직접 빌드

필요한 것: Geode SDK **v6.2.0**(v5는 GD 2.2081 전용이라 쓸 수 없음), Geode CLI, CMake 3.25 이상.
Windows는 Visual Studio 2022, 안드로이드는 Android NDK가 필요합니다. Geode v6이 C++23을 요구합니다.

```bat
geode sdk install
geode sdk update 6.2.0

:: Windows
geode sdk install-binaries --version 6.2.0
geode build

:: 안드로이드 (ANDROID_NDK_ROOT를 NDK 경로로 설정)
geode sdk install-binaries --platform android64 --version 6.2.0
geode build --platform android64
```

바인딩에 대상 함수가 있는지 다시 확인하려면:

```
python tools/verify_hooks.py <bindings 저장소> <geode SDK 저장소>
```

## 벤치마크

조작
| | Windows | 안드로이드 |
|---|---|---|
| 측정 시작/중지 | F9 | 일시정지 메뉴의 `Bench` |
| 화면 표시 | F8 | 일시정지 메뉴의 `Stats` |

원본과 비교하려면 `Enable Optimizations`를 끄고 재시작해 한 번, 켜고 재시작해 한 번 같은 구간을 잽니다.
JSON의 `renderer`가 `vanilla`와 `optimized`로 구분됩니다.

안드로이드는 화면 주사율보다 빠르게 그릴 수 없으므로 FPS 배수 대신 **`summary.cpu_ms`**(프레임당 CPU 시간)를 비교하세요.
같은 이유로 안드로이드 결과의 `comparable`은 항상 `false`입니다.

준비 (Windows)
1. 게임 설정에서 **수직 동기화를 끄고** FPS 제한을 최대로 올립니다. 그래픽 드라이버의 수직 동기화도 끕니다.
2. 모드 설정의 `Profile Mode`를 끄고 게임을 다시 시작합니다.
3. 해상도, 텍스처 품질, 저사양 모드(LDM), 다른 모드 구성을 원본과 모드 측정에서 똑같이 맞춥니다.

측정
1. 레벨에 들어가 측정을 시작합니다. 레벨이 재시작되고, 재시작 후 `Segment Start`초부터 `Segment Length`초 동안 기록합니다.
   구간은 벽시계가 아니라 **레벨 시간** 기준이라 FPS가 달라도 같은 장면을 잽니다.
2. 유효한 실행이 `Runs`번 모이면 끝납니다. 중간에 멈추려면 같은 키나 버튼을 다시 누릅니다.
3. 구간 안에서 죽거나 일시정지한 실행은 무효로 표시되고 요약에서 빠집니다. 이 모드는 판정을 건드리지 않으므로
   무적 기능이 없습니다. 어려운 레벨은 시작 위치, 오토 구간, 또는 별도의 노클립 모드를 양쪽에 똑같이 쓰세요.

결과는 모드 저장 폴더의 `bench/날짜-시각.json`(요약)과 `.csv`(프레임별 시간)에 저장됩니다.

| 항목 | 정의 |
|---|---|
| `avg_fps` | 프레임 수 / 전체 시간 |
| `low_1pct_fps` | 가장 느린 1% 프레임의 평균 시간의 역수 |
| `swap_ms` | 화면 교체에 쓴 시간. GPU나 수직 동기화를 기다린 시간이 포함됨. 안드로이드에서는 `drawScene`과 다음 `drawScene` 사이의 시간 |
| `cpu_ms` | 프레임 시간 − `swap_ms`. 드라이버가 다른 GL 호출에서 기다렸다면 그 시간도 포함됨 |
| `comparable` | 수직 동기화, FPS 제한, 3회 미만, 프로파일 모드 등 비교를 망치는 조건이 없으면 `true` |

`comparable`이 `false`인 결과는 원본 대비 배수를 계산하는 데 쓰지 마세요. 이유는 `warnings`에 있습니다.

## 프로파일

`Profile Mode`를 켜고 게임을 다시 시작한 뒤 화면 표시를 켜거나 측정합니다.
함수 타이머가 게임을 느리게 하므로 여기서 나온 FPS는 비교에 쓰지 않습니다.

- `exclusive_ms`: 측정 중인 다른 함수를 뺀 순수 시간. **병목은 이 값이 큰 순서로 봅니다.**
- `gpu_span_ms`: GPU가 프레임의 첫 명령부터 마지막 명령까지 쓴 시간. CPU를 기다리며 쉰 시간이 들어 있어 실제 작업량의 상한입니다.
- `gpu_lag_ms`: CPU가 마지막 명령을 낸 뒤 GPU가 끝낼 때까지의 시간. 프레임 시간의 25% 미만이면 `CPU`, 75%를 넘으면 `GPU` 병목으로 표시합니다.
- `quads`: 프레임당 배치로 그린 스프라이트 수. 화면에 보이는 양을 가늠하는 값입니다.
- `draw_calls`: `libcocos2d.dll`과 `GeometryDash.exe`가 부른 glDrawElements/glDrawArrays 수. Windows에서만 셉니다. 셀 수 없으면 항목이 빠지고 이유가 `gl_counters`에 남습니다.

## 소스

| 파일 | 역할 |
|---|---|
| `src/Optimizer.*` | 최적화 훅과 안드로이드 성능 힌트 |
| `src/AtlasUploader.hpp`, `src/QuadCull.hpp` | GPU로 보낼 양 줄이기 (`tests/test_gl.cpp`로 검증) |
| `src/ModHooks.*`, `src/HookDispatch.hpp` | 다른 모드의 훅을 거치는 비용 줄이기 (`tests/test_hooks.cpp`로 검증) |
| `src/Moves.*`, `src/Lookahead.hpp` | 움직일 오브젝트를 미리 캐시에 올리기 (`tests/test_core.cpp`로 검증) |
| `src/Quality.*` | 파티클 양 옵션 |
| `src/CrashFlag.hpp`, `src/LastExit.hpp` | 튕긴 구간 기록, 안드로이드 종료 이유 읽기 |
| `src/AbTuner.hpp`, `src/WorkerPool.hpp` | 켬/끔 자동 비교, 스레드 풀 (`tests/test_core.cpp`로 검증) |
| `src/CpuReport.*` | `Stats`의 함수별 시간과 보고서 (안드로이드) |
| `src/Sampler.hpp`, `src/CpuProfile.hpp` | 실행 중인 함수를 일정한 간격으로 기록하고 집계 (`tests/test_profile.cpp`로 검증) |
| `src/Symbols.hpp`, `src/CodeDump.hpp` | 주소로 함수 이름 찾기, 함수의 원래 기계어 읽기 (`tests/test_profile.cpp`로 검증) |
| `src/Hooks.cpp` | 측정용 후킹. 원본을 그대로 호출하고 시간만 잰다 |
| `src/Session.*` | 프레임 집계, 반복 측정, 결과 저장, 화면 표시 |
| `src/Profiler.hpp`, `src/FrameStats.hpp` | 계층형 타이머, 통계 (`tests/test_core.cpp`로 검증) |
| `src/GLCounters.*`, `src/GpuTimer.hpp` | 드로우콜·업로드 계수, GPU 타임스탬프 |

## Bismuth

[Bismuth](https://github.com/iliasHDZ/Bismuth)의 라이선스는 GPLv3에 "AI로 수정한 경우 바이너리를 배포할 수 없다"는 조항이 더해진 것입니다.
이 프로젝트는 공개된 설명 문서만 참고했으며 Bismuth의 소스나 셰이더를 복사하지 않습니다.
