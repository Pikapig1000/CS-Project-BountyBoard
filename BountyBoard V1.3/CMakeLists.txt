cmake_minimum_required(VERSION 3.20)
project(BountyBoard LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(SQLite3 REQUIRED)
find_package(OpenSSL REQUIRED)
find_package(Threads REQUIRED)

add_executable(bounty_board_server
    backend/src/main.cpp
)

target_link_libraries(bounty_board_server PRIVATE
    SQLite::SQLite3
    OpenSSL::Crypto
    Threads::Threads
)

target_compile_definitions(bounty_board_server PRIVATE
    FRONTEND_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
    DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data"
)

target_compile_options(bounty_board_server PRIVATE -Wall -Wextra -Wpedantic)
