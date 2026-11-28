# A source-built, pinned HLSL/fx_2_0 compiler. Only the portable shader library
# is linked; this does not use vkd3d's Windows or Vulkan runtime.
set(RECOMP_HLSL_DEFAULT OFF)
if(NOT CMAKE_CROSSCOMPILING AND (APPLE OR CMAKE_SYSTEM_NAME STREQUAL "Linux"))
  set(RECOMP_HLSL_DEFAULT ON)
endif()
option(RECOMP_HLSL "Build the native D3DX9 HLSL/effect compiler" ${RECOMP_HLSL_DEFAULT})
if(RECOMP_HLSL)
  include(ExternalProject)
  include(FetchContent)
  find_program(RECOMP_HLSL_MAKE make REQUIRED)
  find_program(RECOMP_HLSL_FLEX flex REQUIRED)
  find_program(RECOMP_HLSL_PKG_CONFIG pkg-config REQUIRED)
  set(hlsl_prefix "${CMAKE_BINARY_DIR}/hlsl")
  # Bison on macOS is 2.3; the upstream grammars need the modern %code API.
  set(RECOMP_HLSL_BISON "$ENV{BISON}" CACHE FILEPATH "Existing Bison 3 or newer; otherwise bootstrap it")
  if(RECOMP_HLSL_BISON)
    execute_process(COMMAND "${RECOMP_HLSL_BISON}" --version OUTPUT_VARIABLE bison_version RESULT_VARIABLE bison_status)
    if(NOT bison_status EQUAL 0 OR NOT bison_version MATCHES "GNU Bison[^\n]* [3-9]\.")
      message(FATAL_ERROR "RECOMP_HLSL_BISON must name Bison 3 or newer")
    endif()
    add_custom_target(recomp_bison)
  else()
    ExternalProject_Add(recomp_bison
      URL https://ftp.gnu.org/gnu/bison/bison-3.8.2.tar.xz
      URL_HASH SHA256=9bba0214ccf7f1079c5d59210045227bcf619519840ebfa80cd3849cff5a5bf2
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    PREFIX "${hlsl_prefix}/bison-build"
    CONFIGURE_COMMAND ${CMAKE_COMMAND} -E env CC=${CMAKE_C_COMPILER}
      <SOURCE_DIR>/configure --prefix=${hlsl_prefix}/bison --disable-nls
    BUILD_COMMAND ${RECOMP_HLSL_MAKE} -j4
    INSTALL_COMMAND ${RECOMP_HLSL_MAKE} install
    BUILD_BYPRODUCTS "${hlsl_prefix}/bison/bin/bison"
    LOG_DOWNLOAD ON LOG_CONFIGURE ON LOG_BUILD ON LOG_INSTALL ON)
    set(RECOMP_HLSL_BISON "${hlsl_prefix}/bison/bin/bison")
  endif()
  FetchContent_Declare(recomp_spirv_headers
    URL https://codeload.github.com/KhronosGroup/SPIRV-Headers/tar.gz/496543121ce6419f23d6fa5d7194ba66c36212d2
    URL_HASH SHA256=a9bb9c48713245eacf97cc539b6f1d45405a92d8813f8b82e635f0a085ee9898
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
  FetchContent_MakeAvailable(recomp_spirv_headers)
  file(MAKE_DIRECTORY "${hlsl_prefix}/include" "${hlsl_prefix}/lib")
  ExternalProject_Add(recomp_vkd3d_shader
    URL https://dl.winehq.org/vkd3d/source/vkd3d-2.1.tar.xz
    URL_HASH SHA256=7510146aff2adfb4ae07ab890701a607e5ff7c66e57100cfc9f630ec92eeda6a
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    PREFIX "${hlsl_prefix}/vkd3d-build"
    DEPENDS recomp_bison
    PATCH_COMMAND ${CMAKE_COMMAND} -DSOURCE_DIR=<SOURCE_DIR>
      -DPATCH_FILE=${POP_ROOT}/cmake/patches/vkd3d-fx2-inline-shaders.patch
      -P ${POP_ROOT}/cmake/ApplySourcePatch.cmake
    # Shader model 2/3 effects as fxc accepts them: pow(0, n) folds through a
    # non-finite log2, and stencil operations take D3DSTENCILOP values.
    COMMAND ${CMAKE_COMMAND} -DSOURCE_DIR=<SOURCE_DIR>
      -DPATCH_FILE=${POP_ROOT}/cmake/patches/vkd3d-fx2-sm3-compat.patch
      -P ${POP_ROOT}/cmake/ApplySourcePatch.cmake
    CONFIGURE_COMMAND ${CMAKE_COMMAND} -E env
      CC=${CMAKE_C_COMPILER} BISON=${RECOMP_HLSL_BISON} FLEX=${RECOMP_HLSL_FLEX}
      # Upstream configure also probes the Vulkan runtime, even though this
      # project builds only libvkd3d-shader. This unused soname suppresses that
      # runtime probe; no Vulkan loader is built, linked or loaded here.
      SONAME_LIBVULKAN=shader-only-not-loaded
      PERL5LIB=${POP_ROOT}/cmake/perl
      "CPPFLAGS=-I${POP_ROOT}/third_party/vulkan-headers/include -I${recomp_spirv_headers_SOURCE_DIR}/include"
      PKG_CONFIG=${RECOMP_HLSL_PKG_CONFIG} PKG_CONFIG_LIBDIR=${hlsl_prefix}/empty-pkgconfig
      <SOURCE_DIR>/configure --prefix=${hlsl_prefix} --disable-shared --enable-static
        --disable-tests --disable-demos
    BUILD_COMMAND ${CMAKE_COMMAND} -E env PERL5LIB=${POP_ROOT}/cmake/perl
      ${RECOMP_HLSL_MAKE} -j4 libs/vkd3d-shader/hlsl.tab.h libs/vkd3d-shader/preproc.tab.h
        include/private/spirv_grammar.h include/private/vkd3d_version.h
    COMMAND ${CMAKE_COMMAND} -E env PERL5LIB=${POP_ROOT}/cmake/perl
      ${RECOMP_HLSL_MAKE} -j4 libvkd3d-shader.la
    INSTALL_COMMAND ${CMAKE_COMMAND} -E copy <BINARY_DIR>/.libs/libvkd3d-shader.a ${hlsl_prefix}/lib/libvkd3d-shader.a
    COMMAND ${CMAKE_COMMAND} -E copy <SOURCE_DIR>/include/vkd3d_shader.h <SOURCE_DIR>/include/vkd3d_types.h ${hlsl_prefix}/include
    BUILD_BYPRODUCTS "${hlsl_prefix}/lib/libvkd3d-shader.a"
    LOG_DOWNLOAD ON LOG_CONFIGURE ON LOG_BUILD ON LOG_INSTALL ON)
  add_library(recomp_hlsl STATIC IMPORTED GLOBAL)
  set_target_properties(recomp_hlsl PROPERTIES IMPORTED_LOCATION "${hlsl_prefix}/lib/libvkd3d-shader.a"
    INTERFACE_INCLUDE_DIRECTORIES "${hlsl_prefix}/include")
  add_dependencies(recomp_hlsl recomp_vkd3d_shader)
  set_property(TARGET recomp_hlsl PROPERTY INTERFACE_LINK_LIBRARIES "${CMAKE_DL_LIBS}")
endif()
function(pop_link_hlsl target)
  if(RECOMP_HLSL)
    target_compile_definitions(${target} PRIVATE RECOMP_HAS_HLSL=1)
    target_link_libraries(${target} PUBLIC recomp_hlsl)
    add_dependencies(${target} recomp_vkd3d_shader)
  endif()
endfunction()
