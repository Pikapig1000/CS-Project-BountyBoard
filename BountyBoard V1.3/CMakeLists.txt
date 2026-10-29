cmake_minimum_required(VERSION 3.20)
project(BountyBoard LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(SQLite3 REQUIRED)
find_package(OpenSSL REQUIRED)

add_executable(bounty_board_server
    backend/src/main.cpp
)

target_link_libraries(bounty_board_server
    PRIVATE
    SQLite::SQLite3
    OpenSSL::Crypto
)

file(TO_CMAKE_PATH "${CMAKE_CURRENT_SOURCE_DIR}" PROJECT_ROOT_PATH)
target_compile_definitions(
    bounty_board_server
    PRIVATE PROJECT_ROOT="${PROJECT_ROOT_PATH}"
)
