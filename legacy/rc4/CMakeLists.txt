cmake_minimum_required(VERSION 3.22)
project(rc4_standalone LANGUAGES CXX)

# No Vulkan loader linkage. The host supplies vkGetInstanceProcAddr.
find_path(RC4_VULKAN_INCLUDE vulkan/vulkan.h
          HINTS "$ENV{VULKAN_SDK}/Include" "$ENV{VULKAN_SDK}/include" REQUIRED)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
find_program(RC4_GLSLANG glslangValidator HINTS "$ENV{VULKAN_SDK}/Bin" "$ENV{VULKAN_SDK}/bin" REQUIRED)
find_program(RC4_SPIRV_OPT spirv-opt HINTS "$ENV{VULKAN_SDK}/Bin" "$ENV{VULKAN_SDK}/bin" REQUIRED)

add_library(rc4_standalone STATIC src/engine.cc src/rc3/rc3_context.cc)
add_library(rc4::engine ALIAS rc4_standalone)
target_compile_features(rc4_standalone PUBLIC cxx_std_20)
target_include_directories(rc4_standalone
  PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include" "${RC4_VULKAN_INCLUDE}"
  PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src" "${CMAKE_CURRENT_BINARY_DIR}/generated")

function(rc4_shader output source symbol)
  set(shader "${CMAKE_CURRENT_SOURCE_DIR}/shaders/${source}")
  set(header "${CMAKE_CURRENT_BINARY_DIR}/generated/${output}.h")
  get_filename_component(dir "${shader}" DIRECTORY)
  file(GLOB includes CONFIGURE_DEPENDS "${dir}/*.glsl")
  set(compiler "${CMAKE_CURRENT_SOURCE_DIR}/tools/compile_vulkan13_shader.py")
  add_custom_command(OUTPUT "${header}"
    COMMAND "${Python3_EXECUTABLE}" "${compiler}" "${RC4_GLSLANG}" "${RC4_SPIRV_OPT}"
            "${shader}" "${header}" "${symbol}" ${ARGN}
    DEPENDS "${shader}" ${includes} "${compiler}"
    VERBATIM)
  target_sources(rc4_standalone PRIVATE "${header}")
endfunction()

rc4_shader(rc3_crop rc3/crop.comp standalone_rc3_crop_spv)
rc4_shader(rc3_d0 rc3/d0_frontend.comp standalone_rc3_d0_spv)
rc4_shader(rc3_d0a rc3/d0a_lattice.comp standalone_rc3_d0a_spv)
rc4_shader(rc3_d0b rc3/d0b_luma_full.comp standalone_rc3_d0b_spv)
rc4_shader(rc3_d0p rc3/d0p_photo.comp standalone_rc3_d0p_spv)
rc4_shader(rc3_d1 rc3/d1_evidence.comp standalone_rc3_d1_spv)
rc4_shader(rc3_d2_h0 rc3/d2_refine.comp standalone_rc3_d2_h0_spv -DZFG_H1_ENABLED=0)
rc4_shader(rc3_d3 rc3/d3_cells.comp standalone_rc3_d3_spv)
rc4_shader(rc3_d4 rc3/d4_fine.comp standalone_rc3_d4_spv)
rc4_shader(rc3_d4sg rc3/d4_fine.comp standalone_rc3_d4sg_spv -DZFG_SUBGROUP=1)
rc4_shader(rc3_d4c rc3/d4c_camera.comp standalone_rc3_d4c_spv)
rc4_shader(rc3_d4cc rc3/d4c_cost.comp standalone_rc3_d4cc_spv)
rc4_shader(rc3_d4cp rc3/d4c_pick.comp standalone_rc3_d4cp_spv)
rc4_shader(rc4_d5a rc4/d5a_resolve.comp standalone_rc4_d5a_spv)
rc4_shader(rc4_d5ah rc4/d5a_resolve.comp standalone_rc4_d5ah_spv -DZFG_HALF=1)
rc4_shader(rc4_dirt_slim rc4/dirt_slim.comp standalone_rc4_dirt_slim_spv)

option(RC4_BUILD_EXAMPLE "Compile the host-side recording example" OFF)
if(RC4_BUILD_EXAMPLE)
  add_library(rc4_record_example OBJECT examples/record_pair.cc)
  target_link_libraries(rc4_record_example PRIVATE rc4::engine)
endif()
