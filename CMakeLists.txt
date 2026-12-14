cmake_minimum_required(VERSION 3.22)
project(VSRecorder LANGUAGES CXX RC)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(MSVC)
  set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

add_executable(VSRecorder WIN32
  src/main.cpp
  src/resource.rc
)

target_compile_definitions(VSRecorder PRIVATE
  UNICODE
  _UNICODE
  _WIN32_WINNT=0x0601
  WINVER=0x0601
  NOMINMAX
)

target_link_libraries(VSRecorder PRIVATE
  gdiplus
  ole32
  user32
  gdi32
  shell32
  advapi32
)

if(MSVC)
  target_compile_options(VSRecorder PRIVATE /W3)
  # Disable auto-generated manifest to prevent duplicate resource error with the one in resource.rc
  target_link_options(VSRecorder PRIVATE "/MANIFEST:NO")
endif()
