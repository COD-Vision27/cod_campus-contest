cmake_minimum_required(VERSION 3.16)
project(contestant_example LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Contestants may replace this file with their own CMake project. Keeping the
# judge protocol include directory configurable makes that migration simple.
set(JUDGE_PROGRAM_DIR "${CMAKE_CURRENT_LIST_DIR}/.." CACHE PATH
    "Path to judge_program, used for the shared-memory protocol header")

find_package(OpenCV REQUIRED)
# find_package(OpenCV REQUIRED COMPONENTS core imgproc dnn)

add_executable(contestant_example src/main.cpp)
target_include_directories(contestant_example PRIVATE
    "${JUDGE_PROGRAM_DIR}/include")
target_link_libraries(contestant_example PRIVATE ${OpenCV_LIBS} pthread rt)
target_compile_options(contestant_example PRIVATE -Wall -Wextra -Wpedantic)
