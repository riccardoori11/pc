cmake_minimum_required(VERSION 3.20)
project(pc LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Debug or Release" FORCE)
endif()

find_package(Threads REQUIRED)

add_executable(pc
    src/main.cpp src/dashboard.cpp src/views.cpp src/canvas.cpp src/terminal.cpp
    src/system.cpp src/disk.cpp src/leftovers.cpp src/repos.cpp src/health.cpp src/tmux.cpp src/update.cpp
    src/history.cpp src/watch.cpp src/base.cpp)
target_compile_options(pc PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
target_link_libraries(pc PRIVATE Threads::Threads)
target_compile_definitions(pc PRIVATE PC_SOURCE_DIR="${CMAKE_SOURCE_DIR}")  # for pc update

option(ENABLE_SANITIZERS "Build with AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
if(ENABLE_SANITIZERS)
    target_compile_options(pc PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(pc PRIVATE -fsanitize=address,undefined)
endif()

install(TARGETS pc RUNTIME DESTINATION bin)
install(FILES completions/pc.bash DESTINATION share/bash-completion/completions RENAME pc)
