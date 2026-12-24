# Copyright 2026 Ashton Six
# SPDX-License-Identifier: Apache-2.0
cmake_minimum_required(VERSION 3.21)
project(IkeaHT LANGUAGES CXX)

add_library(ikea_ht INTERFACE)
add_library(ikea::ht ALIAS ikea_ht)
target_include_directories(ikea_ht INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_compile_features(ikea_ht INTERFACE cxx_std_17)
if(MINGW)
  target_link_libraries(ikea_ht INTERFACE bcrypt)
endif()

# Embedding the source tree contributes just the header target.
if(NOT PROJECT_IS_TOP_LEVEL)
  return()
endif()
include(CTest)
if(BUILD_TESTING)
  find_package(Threads REQUIRED)

  function(check_program name)
    add_executable(${name} ${ARGN})
    target_link_libraries(${name} PRIVATE ikea::ht Threads::Threads)
    if(MSVC)
      target_compile_options(${name} PRIVATE /permissive-)
    endif()
    add_test(NAME ${name} COMMAND ${name})
    set_tests_properties(${name} PROPERTIES TIMEOUT 180)
  endfunction()

  file(GLOB checks CONFIGURE_DEPENDS tests/*.cpp examples/*.cpp)
  foreach(source IN LISTS checks)
    get_filename_component(name "${source}" NAME_WE)
    check_program("${name}" "${source}")
  endforeach()
  check_program(consumer-forward tests/consumer/build.cpp tests/consumer/main.cpp)
  check_program(consumer-reverse tests/consumer/main.cpp tests/consumer/build.cpp)
endif()
