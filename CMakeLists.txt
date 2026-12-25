cmake_minimum_required(VERSION 3.25)
project(libmodbus_cpp26 VERSION 3.2.0 LANGUAGES CXX)

if(NOT MINGW OR NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    message(FATAL_ERROR "Use LLVM-MinGW via the windows-x64 or windows-arm64 preset.")
endif()

option(BUILD_SHARED_LIBS "Build modbus as a DLL" ON)
option(MODBUS_BUILD_EXAMPLES "Build the example programs" ${PROJECT_IS_TOP_LEVEL})

add_library(modbus
    src/modbus.cpp
    src/modbus-data.cpp
    src/modbus-tcp.cpp
    src/modbus-rtu.cpp)
add_library(modbus::modbus ALIAS modbus)
set_target_properties(modbus PROPERTIES PREFIX "")
target_include_directories(modbus PUBLIC
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
    "$<INSTALL_INTERFACE:include>")
target_compile_definitions(modbus PRIVATE
    WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00 _CRT_SECURE_NO_WARNINGS)
target_link_libraries(modbus PRIVATE ws2_32)

if(BUILD_SHARED_LIBS)
    target_compile_definitions(modbus PRIVATE MODBUS_EXPORTS INTERFACE MODBUS_DLL)
endif()
target_compile_options(modbus PUBLIC "$<$<COMPILE_LANGUAGE:CXX>:-std=c++26>" PRIVATE -Wall -Wextra)
# Link the LLVM C++ runtime into the Windows binaries.
target_link_options(modbus PRIVATE -static)

if(MODBUS_BUILD_EXAMPLES)
    add_executable(modbus-read examples/read.cpp)
    target_link_options(modbus-read PRIVATE -static)
    target_link_libraries(modbus-read PRIVATE modbus::modbus)
    install(TARGETS modbus-read RUNTIME DESTINATION bin)
endif()

if(PROJECT_IS_TOP_LEVEL)
    include(CTest)
    if(BUILD_TESTING)
        add_executable(modbus-tests tests/tests.cpp)
        target_link_options(modbus-tests PRIVATE -static)
        target_link_libraries(modbus-tests PRIVATE modbus::modbus ws2_32)
        foreach(suite IN ITEMS data rtu tcp tcp-pi errors proxy boundaries pipeline recovery)
            add_test(NAME ${suite} COMMAND modbus-tests ${suite})
            set_tests_properties(${suite} PROPERTIES TIMEOUT 30)
        endforeach()
    endif()
endif()

install(TARGETS modbus EXPORT modbusTargets
    RUNTIME DESTINATION bin LIBRARY DESTINATION lib ARCHIVE DESTINATION lib)
install(DIRECTORY include/ DESTINATION include)
install(EXPORT modbusTargets FILE modbusConfig.cmake NAMESPACE modbus::
        DESTINATION lib/cmake/modbus)
install(FILES COPYING.LESSER AUTHORS README.md NOTICE.md LICENSE-LLVM.TXT DESTINATION share/modbus)
