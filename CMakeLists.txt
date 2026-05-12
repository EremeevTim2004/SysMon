cmake_minimum_required(VERSION 3.10)
project(sysmon LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

find_package(Boost REQUIRED COMPONENTS system)

add_executable(sysmon src/main.cpp)
target_include_directories(sysmon PRIVATE ${CMAKE_SOURCE_DIR}/include)
target_link_libraries(sysmon Boost::system pthread)