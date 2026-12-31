cmake_minimum_required(VERSION 3.25)
project(subtle C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Debug) # Debug turns on the Vulkan validation layer
endif()

find_package(Vulkan REQUIRED COMPONENTS glslc)
find_package(SDL3 3.4 REQUIRED CONFIG)
find_package(glm REQUIRED CONFIG)
find_package(assimp REQUIRED CONFIG)

# Physics and networking are built from source, always optimized: they are too slow to play with otherwise.
set(USE_ASSERTS OFF)
set(ENABLE_ALL_WARNINGS OFF)
set(OVERRIDE_CXX_FLAGS OFF)
set(INTERPROCEDURAL_OPTIMIZATION OFF)
set(CPP_RTTI_ENABLED ON)
set(CPP_EXCEPTIONS_ENABLED ON)
set(ENABLE_OBJECT_STREAM OFF)
set(ENABLE_INSTALL OFF)
set(DEBUG_RENDERER_IN_DEBUG_AND_RELEASE OFF)
set(PROFILER_IN_DEBUG_AND_RELEASE OFF)
set(FLOATING_POINT_EXCEPTIONS_ENABLED OFF)
set(JPH_USE_VK OFF) # GPU hair simulation, which needs an extra shader compiler
set(JPH_USE_CPU_COMPUTE OFF)
set(BUILD_SHARED_LIB OFF)
set(CMAKE_POLICY_DEFAULT_CMP0077 NEW) # lets the options above through
add_subdirectory(third_party/jolt/Build EXCLUDE_FROM_ALL SYSTEM)
add_subdirectory(third_party/gns EXCLUDE_FROM_ALL SYSTEM)
target_compile_options(Jolt PRIVATE -O2)
target_compile_options(GameNetworkingSockets_s PRIVATE -O2)

# Memory and undefined-behaviour checks for the framework, games and tests. The libraries above are left out: they
# have known findings of their own. No vptr check, as GameNetworkingSockets is built without RTTI.
option(SUBTLE_SANITIZE "Build with AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
if(SUBTLE_SANITIZE)
  set(sanitizers -fsanitize=address,undefined -fno-sanitize=vptr -fno-sanitize-recover=all)
  add_compile_options(${sanitizers} -fno-omit-frame-pointer)
  add_link_options(${sanitizers})
endif()

# Shaders are compiled to SPIR-V and embedded in the binary.
set(SHADER_DIR ${CMAKE_SOURCE_DIR}/engine/shaders)
set(SHADER_OUT ${CMAKE_BINARY_DIR}/shaders)
file(MAKE_DIRECTORY ${SHADER_OUT})
foreach(shader mesh.vert mesh.frag sprite.vert sprite.frag)
  add_custom_command(
    OUTPUT ${SHADER_OUT}/${shader}.inc
    COMMAND Vulkan::glslc --target-env=vulkan1.3 -O -mfmt=c ${SHADER_DIR}/${shader} -o ${SHADER_OUT}/${shader}.inc
    DEPENDS ${SHADER_DIR}/${shader} ${SHADER_DIR}/common.glsl ${SHADER_DIR}/mesh.glsl)
  list(APPEND SHADER_INCS ${SHADER_OUT}/${shader}.inc)
endforeach()

add_library(engine STATIC engine/animation.cpp engine/audio.cpp engine/engine.cpp engine/net.cpp engine/physics.cpp
  engine/renderer.cpp engine/vma.cpp ${SHADER_INCS})
target_include_directories(engine PUBLIC engine PRIVATE ${SHADER_OUT})
target_compile_definitions(engine PUBLIC GLM_FORCE_DEPTH_ZERO_TO_ONE)
target_link_libraries(engine PUBLIC SDL3::SDL3 glm::glm
  PRIVATE Vulkan::Vulkan assimp::assimp Jolt GameNetworkingSockets::static)
set_source_files_properties(engine/animation.cpp engine/audio.cpp engine/engine.cpp engine/net.cpp
  engine/physics.cpp engine/renderer.cpp
  PROPERTIES COMPILE_OPTIONS "-Wall;-Wextra;-Wno-missing-field-initializers")

# Every folder in games/ becomes a program: build/<name>/<name>, with its assets next to it. Git ignores games/.
file(GLOB game_dirs CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/games/*)
foreach(dir ${game_dirs})
  cmake_path(GET dir FILENAME name)
  file(GLOB_RECURSE sources CONFIGURE_DEPENDS ${dir}/*.cpp)
  add_executable(${name} ${sources})
  target_link_libraries(${name} PRIVATE engine)
  set_target_properties(${name} PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/${name})
  file(MAKE_DIRECTORY ${CMAKE_BINARY_DIR}/${name})
  file(CREATE_LINK ${dir}/assets ${CMAKE_BINARY_DIR}/${name}/assets SYMBOLIC)
endforeach()

enable_testing()
foreach(test animation loop net netcode physics smoke)
  add_executable(test_${test} tests/${test}.cpp)
  target_link_libraries(test_${test} PRIVATE engine)
  add_test(NAME ${test} COMMAND test_${test})
  set_tests_properties(${test} PROPERTIES TIMEOUT 60 FAIL_REGULAR_EXPRESSION "Validation Error;VUID-"
    ENVIRONMENT "SDL_AUDIO_DRIVER=dummy")
endforeach()
