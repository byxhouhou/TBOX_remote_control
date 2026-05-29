cmake_minimum_required(VERSION 3.12)
project(tbox_remote_control C)

set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)

add_library(tbox_remote
    src/tbox_remote.c
    src/can_socket_linux.c
    src/mqtt_client_stub.c
)

target_include_directories(tbox_remote PUBLIC include)

add_executable(tbox_remote_demo examples/main.c)
target_link_libraries(tbox_remote_demo PRIVATE tbox_remote)
