cmake_minimum_required(VERSION 3.16)
project(school_competition_judge LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(ENABLE_HIKROBOT "Build the HikRobot camera input" OFF)
find_package(OpenCV REQUIRED COMPONENTS core imgproc videoio highgui)

add_library(judge_core
    src/board_controller.cpp
    src/config.cpp
    src/scoring.cpp
    src/file_protocol.cpp
    src/frame_publisher.cpp
    src/video_recorder.cpp
    src/record_preview.cpp)
target_include_directories(judge_core PUBLIC include)
target_link_libraries(judge_core PUBLIC ${OpenCV_LIBS} pthread rt)
target_compile_options(judge_core PRIVATE -Wall -Wextra -Wpedantic)

add_executable(vision_judge src/main.cpp)
target_link_libraries(vision_judge PRIVATE judge_core)
target_compile_options(vision_judge PRIVATE -Wall -Wextra -Wpedantic)

# Manual hardware diagnostic, deliberately excluded from unattended CTest runs.
add_executable(board_uart_test tools/board_uart_test.cpp)
target_link_libraries(board_uart_test PRIVATE judge_core)
target_compile_options(board_uart_test PRIVATE -Wall -Wextra -Wpedantic)

if(ENABLE_HIKROBOT)
  add_subdirectory(../hikrobot_camera_extracted hikrobot_camera_build)
  target_link_libraries(vision_judge PRIVATE hikrobot_camera)
  target_compile_definitions(vision_judge PRIVATE ENABLE_HIKROBOT=1)
endif()

enable_testing()
add_executable(scoring_test tests/scoring_test.cpp src/scoring.cpp)
target_include_directories(scoring_test PRIVATE include)
target_compile_options(scoring_test PRIVATE -Wall -Wextra -Wpedantic -UNDEBUG)
add_test(NAME scoring_test COMMAND scoring_test)

add_executable(file_protocol_test tests/file_protocol_test.cpp src/file_protocol.cpp)
target_include_directories(file_protocol_test PRIVATE include)
target_compile_options(file_protocol_test PRIVATE -Wall -Wextra -Wpedantic -UNDEBUG)
add_test(NAME file_protocol_test COMMAND file_protocol_test)

add_executable(board_controller_test tests/board_controller_test.cpp src/board_controller.cpp)
target_include_directories(board_controller_test PRIVATE include)
target_compile_options(board_controller_test PRIVATE -Wall -Wextra -Wpedantic -UNDEBUG)
add_test(NAME board_controller_test COMMAND board_controller_test)

add_executable(config_test tests/config_test.cpp src/config.cpp)
target_include_directories(config_test PRIVATE include)
target_link_libraries(config_test PRIVATE ${OpenCV_LIBS})
target_compile_options(config_test PRIVATE -Wall -Wextra -Wpedantic -UNDEBUG)
add_test(NAME config_test COMMAND config_test ${CMAKE_CURRENT_SOURCE_DIR}/config.yaml)

add_executable(uart_protocol_test tests/uart_protocol_test.cpp)
target_link_libraries(uart_protocol_test PRIVATE judge_core)
target_compile_options(uart_protocol_test PRIVATE -Wall -Wextra -Wpedantic -UNDEBUG)
add_test(NAME uart_protocol_test COMMAND uart_protocol_test ${CMAKE_CURRENT_SOURCE_DIR}/config.yaml)
set_tests_properties(uart_protocol_test PROPERTIES TIMEOUT 15)

# Real camera implementation with SDK doubles; never opens physical hardware.
add_executable(camera_regression_test tests/camera_regression_test.cpp
    ../hikrobot_camera_extracted/src/hikrobot_camera.cpp)
target_include_directories(camera_regression_test PRIVATE
    ../hikrobot_camera_extracted/include ../hikrobot_camera_extracted/sdk/include)
target_link_libraries(camera_regression_test PRIVATE ${OpenCV_LIBS} pthread)
target_compile_options(camera_regression_test PRIVATE -Wall -Wextra -Wpedantic -UNDEBUG)
add_test(NAME camera_regression_test COMMAND camera_regression_test)
set_tests_properties(camera_regression_test PROPERTIES TIMEOUT 15)

add_executable(video_recorder_test tests/video_recorder_test.cpp)
target_link_libraries(video_recorder_test PRIVATE judge_core)
target_compile_options(video_recorder_test PRIVATE -Wall -Wextra -Wpedantic -UNDEBUG)
add_test(NAME video_recorder_test COMMAND video_recorder_test)
set_tests_properties(video_recorder_test PROPERTIES TIMEOUT 15)

# Optional end-to-end verification with synthetic images and simulated devices.
find_package(Python3 QUIET COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
  add_test(NAME door_integration_test
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/door_integration_test.py
      $<TARGET_FILE:vision_judge> $<TARGET_FILE:board_uart_test>
      ${CMAKE_CURRENT_SOURCE_DIR}/config.yaml)
  set_tests_properties(door_integration_test PROPERTIES TIMEOUT 35)
endif()

find_program(FFPROBE_EXECUTABLE ffprobe)
find_program(FFMPEG_EXECUTABLE ffmpeg)
if(Python3_Interpreter_FOUND AND FFPROBE_EXECUTABLE AND FFMPEG_EXECUTABLE)
  add_test(NAME video_recording_integration_test
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/video_recording_integration_test.py
      $<TARGET_FILE:vision_judge> ${CMAKE_CURRENT_SOURCE_DIR}/config.yaml
      ${FFPROBE_EXECUTABLE} ${FFMPEG_EXECUTABLE})
  set_tests_properties(video_recording_integration_test PROPERTIES TIMEOUT 40)
endif()

# Qt is only used for optional GUI event injection tests. Production continues
# to use OpenCV HighGUI without a new GUI framework dependency.
find_package(Qt5 QUIET COMPONENTS Widgets Test)
if(TARGET Qt5::Widgets AND TARGET Qt5::Test)
  add_executable(record_preview_test tests/record_preview_test.cpp)
  target_link_libraries(record_preview_test PRIVATE judge_core Qt5::Widgets Qt5::Test)
  target_compile_options(record_preview_test PRIVATE -Wall -Wextra -Wpedantic -UNDEBUG)
  add_test(NAME record_preview_test COMMAND record_preview_test ${CMAKE_CURRENT_SOURCE_DIR}/config.yaml)
  set_tests_properties(record_preview_test PROPERTIES TIMEOUT 20
      ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_AUTO_SCREEN_SCALE_FACTOR=0;QT_ENABLE_HIGHDPI_SCALING=0;QT_SCALE_FACTOR=1")
endif()
