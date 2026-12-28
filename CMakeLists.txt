cmake_minimum_required(VERSION 3.25)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_VISIBILITY_PRESET hidden)

project(RenderOptimizer VERSION 0.3.0)

if (NOT DEFINED ENV{GEODE_SDK})
    message(FATAL_ERROR "GEODE_SDK 환경 변수를 Geode SDK v6.2.0 경로로 설정하세요")
endif()

file(GLOB SOURCES CONFIGURE_DEPENDS src/*.cpp)
add_library(${PROJECT_NAME} SHARED ${SOURCES})

add_subdirectory($ENV{GEODE_SDK} ${CMAKE_CURRENT_BINARY_DIR}/geode)

# Geode v5는 GD 2.2081용이다. 잘못된 SDK로 빌드되면 오프셋이 전부 어긋난다.
if (NOT GEODE_GD_VERSION STREQUAL "2.2091")
    message(FATAL_ERROR "이 모드는 GD 2.2091용 SDK(Geode v6.2.0)가 필요합니다. 현재 SDK: GD ${GEODE_GD_VERSION}")
endif()

if (ANDROID)
    target_link_libraries(${PROJECT_NAME} EGL)
endif()

setup_geode_mod(${PROJECT_NAME})
