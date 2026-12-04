cmake_minimum_required(VERSION 3.16)
project(NestdaqAnalyzer CXX)

# The code is C++17. ROOT's targets raise the standard if ROOT itself was built with a newer one.
if(NOT DEFINED CMAKE_CXX_STANDARD)
  set(CMAKE_CXX_STANDARD 17)
endif()
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Build type" FORCE)
endif()

# ------------------------------------------------------------------------------
# Options and external locations (no machine-specific defaults)
# ------------------------------------------------------------------------------
set(NESTDAQ_USER_IMPL_DIR "${CMAKE_CURRENT_SOURCE_DIR}/external/nestdaq-user-impl"
    CACHE PATH "nestdaq-user-impl source directory (data format headers)")
set(NDA_BUILD_DEVICES "AUTO" CACHE STRING "Build the FairMQ devices: AUTO (if FairMQ is found), ON or OFF")
set_property(CACHE NDA_BUILD_DEVICES PROPERTY STRINGS AUTO ON OFF)
option(NDA_BUILD_LEGACY "Build the original OnlineAnalysisSlicer and OnlineAnalysisTFBuilder devices" OFF)
set(NESTDAQ_UNPACKER_SRC_DIR "" CACHE PATH "NestdaqUnpacker src directory (only for NDA_BUILD_LEGACY)")
option(NDA_BUILD_TESTS "Build the unit tests" ON)

if(NOT EXISTS "${NESTDAQ_USER_IMPL_DIR}/TimeFrameHeader.h")
  message(FATAL_ERROR "nestdaq-user-impl headers not found in ${NESTDAQ_USER_IMPL_DIR}. "
                      "Run 'git submodule update --init' or set NESTDAQ_USER_IMPL_DIR.")
endif()

set(NDA_WARNINGS -Wall -Wextra)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")

# ------------------------------------------------------------------------------
# Core: data format and small utilities (no ROOT, no FairMQ)
# ------------------------------------------------------------------------------
add_library(nda_format STATIC
  core/format/Frames.cc
  core/format/FileReader.cc
  core/util/Sha256.cc
)
target_include_directories(nda_format PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/core")
# The nestdaq-user-impl headers use anonymous structs in unions; treat them as system headers.
target_include_directories(nda_format SYSTEM PUBLIC "${NESTDAQ_USER_IMPL_DIR}")
target_compile_options(nda_format PRIVATE ${NDA_WARNINGS})

# ------------------------------------------------------------------------------
# Core: monitor framework and generic modules (ROOT histograms, no FairMQ)
# ------------------------------------------------------------------------------
find_package(ROOT REQUIRED COMPONENTS Core RIO Hist RHTTP Gpad)

add_library(nda_monitor STATIC
  core/monitor/HistRegistry.cc
  core/monitor/ControlServer.cc
  core/monitor/BrowserResetScript.cc
  core/monitor/Engine.cc
  core/modules/FemTable.cc
  core/modules/DaqHealthModule.cc
  core/modules/ChannelModule.cc
)
target_link_libraries(nda_monitor PUBLIC nda_format ROOT::Core ROOT::RIO ROOT::Hist ROOT::RHTTP ROOT::Gpad)
target_compile_options(nda_monitor PRIVATE ${NDA_WARNINGS})

# ------------------------------------------------------------------------------
# Experiment-specific modules. Their parameters are given at run time.
# ------------------------------------------------------------------------------
add_library(nda_e88 STATIC
  experiments/e88/Params.cc
  experiments/e88/MatrixBoundary.cc
  experiments/e88/T1RateScan.cc
  experiments/e88/E88Module.cc
  experiments/e88/Setup.cc
)
target_include_directories(nda_e88 PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/experiments")
target_link_libraries(nda_e88 PUBLIC nda_monitor)
target_compile_options(nda_e88 PRIVATE ${NDA_WARNINGS})

# ------------------------------------------------------------------------------
# Applications that read files (no FairMQ)
# ------------------------------------------------------------------------------
add_executable(nda-replay apps/nda-replay.cc)
target_link_libraries(nda-replay PRIVATE nda_e88)
target_compile_options(nda-replay PRIVATE ${NDA_WARNINGS})
install(TARGETS nda-replay RUNTIME DESTINATION bin)
add_executable(nda-t1-rate apps/nda-t1-rate.cc)
target_link_libraries(nda-t1-rate PRIVATE nda_e88)
target_compile_options(nda-t1-rate PRIVATE ${NDA_WARNINGS})
install(TARGETS nda-t1-rate RUNTIME DESTINATION bin)

# ------------------------------------------------------------------------------
# FairMQ devices
# ------------------------------------------------------------------------------
set(_nda_need_fairmq OFF)
if(NDA_BUILD_DEVICES STREQUAL "ON" OR NDA_BUILD_LEGACY)
  find_package(FairMQ REQUIRED)
  set(_nda_need_fairmq ON)
elseif(NDA_BUILD_DEVICES STREQUAL "AUTO")
  find_package(FairMQ QUIET)
  if(FairMQ_FOUND)
    set(_nda_need_fairmq ON)
  else()
    message(STATUS "FairMQ not found: the FairMQ devices are not built (nda-replay only)")
  endif()
endif()

if(_nda_need_fairmq)
  # Dependencies of FairMQ (same pattern as the original NestdaqAnalyzer build).
  foreach(dep IN LISTS FairMQ_PACKAGE_DEPENDENCIES)
    if(FairMQ_${dep}_COMPONENTS)
      if(${dep} MATCHES "Boost")
        find_package(${dep} ${FairMQ_${dep}_VERSION} COMPONENTS ${FairMQ_${dep}_COMPONENTS} program_options)
      else()
        find_package(${dep} ${FairMQ_${dep}_VERSION} COMPONENTS ${FairMQ_${dep}_COMPONENTS})
      endif()
    else()
      find_package(${dep} ${FairMQ_${dep}_VERSION})
    endif()
  endforeach()
  if(NOT TARGET FairLogger::FairLogger)
    find_package(FairLogger REQUIRED)
  endif()
endif()

if(_nda_need_fairmq AND NOT NDA_BUILD_DEVICES STREQUAL "OFF")
  add_executable(nda-online-monitor devices/nda-online-monitor.cxx)
  target_link_libraries(nda-online-monitor PRIVATE nda_e88 FairMQ::FairMQ FairLogger::FairLogger)
  target_compile_options(nda-online-monitor PRIVATE ${NDA_WARNINGS})
  install(TARGETS nda-online-monitor RUNTIME DESTINATION bin)
endif()

# Original devices of NestdaqAnalyzer, kept until the new modules replace them.
if(NDA_BUILD_LEGACY)
  if(NOT EXISTS "${NESTDAQ_UNPACKER_SRC_DIR}/NodeUnpacker.cc")
    message(FATAL_ERROR "NDA_BUILD_LEGACY needs NESTDAQ_UNPACKER_SRC_DIR (NestdaqUnpacker/src)")
  endif()
  find_package(Boost REQUIRED COMPONENTS iostreams)
  include_directories(
    ${NESTDAQ_USER_IMPL_DIR}
    ${NESTDAQ_UNPACKER_SRC_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/NestdaqTFSlicer
    ${Boost_INCLUDE_DIRS}
  )
  add_subdirectory(NestdaqTFSlicer)
  add_subdirectory(analyzer)
endif()

# ------------------------------------------------------------------------------
# Tests
# ------------------------------------------------------------------------------
if(NDA_BUILD_TESTS)
  enable_testing()
  add_executable(test_format test/test_format.cc)
  target_link_libraries(test_format PRIVATE nda_format)
  add_test(NAME format COMMAND test_format)
  add_executable(test_modules test/test_modules.cc)
  target_link_libraries(test_modules PRIVATE nda_monitor)
  add_test(NAME modules COMMAND test_modules)
  add_executable(test_monitor test/test_monitor.cc)
  target_link_libraries(test_monitor PRIVATE nda_monitor)
  add_test(NAME monitor COMMAND test_monitor)
  add_executable(test_e88 test/test_e88.cc)
  target_link_libraries(test_e88 PRIVATE nda_e88)
  add_test(NAME e88 COMMAND test_e88)
  add_executable(test_matrix_boundary test/test_matrix_boundary.cc)
  target_link_libraries(test_matrix_boundary PRIVATE nda_e88)
  add_test(NAME matrix_boundary COMMAND test_matrix_boundary)
  add_executable(test_t1_rate test/test_t1_rate.cc)
  target_link_libraries(test_t1_rate PRIVATE nda_e88)
  add_test(NAME t1_rate COMMAND test_t1_rate)
  # Runs the conformance cases of the parameter repository given by the environment variable E88PARAM_DIR
  # (kept outside this repository); skipped when it is not set.
  add_executable(test_e88_conformance test/test_e88_conformance.cc)
  target_link_libraries(test_e88_conformance PRIVATE nda_e88)
  add_test(NAME e88_conformance COMMAND test_e88_conformance)
  set_tests_properties(e88_conformance PROPERTIES SKIP_RETURN_CODE 77)
  # The developer tool tools/analyzer-dev.py (tested with a stand-in for nda-replay).
  find_package(Python3 COMPONENTS Interpreter)
  find_program(NDA_NODE_EXECUTABLE node)
  if(NDA_NODE_EXECUTABLE)
    add_test(NAME browser_reset COMMAND ${NDA_NODE_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/test/test_browser_reset.mjs")
  endif()
  if(Python3_FOUND)
    add_test(NAME analyzer_dev COMMAND ${Python3_EXECUTABLE} -m unittest discover -s "${CMAKE_CURRENT_SOURCE_DIR}/tools"
             -p "test_analyzer_dev.py")
    add_test(NAME follow_run COMMAND ${Python3_EXECUTABLE} -m unittest discover -s "${CMAKE_CURRENT_SOURCE_DIR}/tools"
             -p "test_follow_run.py")
    add_test(NAME follow_latest COMMAND ${Python3_EXECUTABLE} -m unittest discover -s "${CMAKE_CURRENT_SOURCE_DIR}/tools"
             -p "test_follow_latest.py")
  endif()
  set_target_properties(test_format test_modules test_monitor test_e88 test_matrix_boundary test_t1_rate test_e88_conformance PROPERTIES
                        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/test")
endif()
