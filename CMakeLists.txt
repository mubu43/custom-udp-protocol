cmake_minimum_required(VERSION 3.16)
project(CustomRUDP VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Compiler flags
add_compile_options(
    -Wall -Wextra -Wpedantic
    -march=native
    -O2
)

set(CMAKE_CXX_FLAGS_RELEASE "-O3 -DNDEBUG -march=native -flto")

# --- RUDP Library (shared between sender and receiver) ---
add_library(rudp_lib STATIC
    src/protocol.cpp
    src/rtt_estimator.cpp
    src/timer_wheel.cpp
    src/sliding_window.cpp
    src/congestion_control.cpp
    src/rudp_connection.cpp
)

target_include_directories(rudp_lib PUBLIC ${CMAKE_SOURCE_DIR}/include)
target_link_libraries(rudp_lib PUBLIC pthread)

# --- RUDP Sender Application ---
add_executable(rudp_sender
    src/rudp_sender.cpp
)
target_link_libraries(rudp_sender PRIVATE rudp_lib)

# --- RUDP Receiver Application ---
add_executable(rudp_receiver
    src/rudp_receiver.cpp
)
target_link_libraries(rudp_receiver PRIVATE rudp_lib)

# --- File Transfer Test (end-to-end with MD5 verification) ---
add_executable(rudp_file_transfer
    tools/file_transfer_test.cpp
)
target_link_libraries(rudp_file_transfer PRIVATE rudp_lib)
