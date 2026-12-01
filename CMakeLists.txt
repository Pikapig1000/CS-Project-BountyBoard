# Builds the C++17 Bounty Board backend and links SQLite3, OpenSSL, and platform networking libraries.
cmake_minimum_required(VERSION 3.20)
project(BountyboardProjectPrototype LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(SQLite3 REQUIRED)
find_package(OpenSSL REQUIRED)
find_package(Threads REQUIRED)

add_executable(bounty_board_server backend/src/main.cpp)

target_link_libraries(bounty_board_server PRIVATE SQLite::SQLite3 OpenSSL::Crypto Threads::Threads)
if(WIN32)
    target_link_libraries(bounty_board_server PRIVATE ws2_32 advapi32)
endif()

file(TO_CMAKE_PATH "${CMAKE_SOURCE_DIR}" BOUNTY_PROJECT_ROOT)
target_compile_definitions(bounty_board_server PRIVATE PROJECT_ROOT="${BOUNTY_PROJECT_ROOT}")
