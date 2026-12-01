cmake_minimum_required(VERSION 3.22)

project(obs-power-blur VERSION 0.1.0 LANGUAGES C)

set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)

add_library(${PROJECT_NAME} MODULE
  src/plugin-main.c
  src/power-blur-filter.c
  src/scene-items.c
  src/scene-items.h
  src/live-state.c
  src/live-state.h
)

target_compile_definitions(${PROJECT_NAME} PRIVATE PLUGIN_VERSION="${PROJECT_VERSION}")

# ---------------------------------------------------------------------------
# Depth Blur and Depth Key (macOS): Depth Anything V2 Small through Core ML.
#
# The model is not in git. tools/fetch-depth-model.sh downloads it into
# models/, and the build compiles it to .mlmodelc inside the bundle.
# ---------------------------------------------------------------------------

if(APPLE)
  enable_language(OBJC)
  target_sources(${PROJECT_NAME} PRIVATE
    src/depth-blur-filter.c
    src/depth-input.c
    src/depth-input.h
    src/depth-key-filter.c
    src/depth-model.h
    src/depth-model.m
    src/depth-post.c
    src/depth-post.h
    src/depth-share.c
    src/depth-share.h
    src/depth-worker.c
    src/depth-worker.h)
  set_source_files_properties(src/depth-model.m PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
  target_link_libraries(${PROJECT_NAME} PRIVATE
    "-framework Foundation" "-framework CoreML" "-framework CoreVideo" "-framework Accelerate")

  set(DEPTH_MODEL_NAME DepthAnythingV2SmallF16)
  set(DEPTH_MODEL_PACKAGE "${CMAKE_CURRENT_SOURCE_DIR}/models/${DEPTH_MODEL_NAME}.mlpackage")
  if(EXISTS "${DEPTH_MODEL_PACKAGE}/Manifest.json")
    set(_compiled "${CMAKE_CURRENT_BINARY_DIR}/models/${DEPTH_MODEL_NAME}.mlmodelc")
    add_custom_command(
      OUTPUT "${_compiled}/coremldata.bin"
      COMMAND "${CMAKE_COMMAND}" -E rm -rf "${_compiled}"
      COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/models"
      COMMAND xcrun coremlcompiler compile "${DEPTH_MODEL_PACKAGE}" "${CMAKE_CURRENT_BINARY_DIR}/models" > /dev/null
      DEPENDS "${DEPTH_MODEL_PACKAGE}/Manifest.json"
              "${DEPTH_MODEL_PACKAGE}/Data/com.apple.CoreML/model.mlmodel"
              "${DEPTH_MODEL_PACKAGE}/Data/com.apple.CoreML/weights/weight.bin"
      COMMENT "Compiling the depth model")
    add_custom_target(depth-model DEPENDS "${_compiled}/coremldata.bin")
    add_dependencies(${PROJECT_NAME} depth-model)
    add_custom_command(TARGET ${PROJECT_NAME} POST_BUILD
      COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_BUNDLE_CONTENT_DIR:${PROJECT_NAME}>/Resources/models"
      COMMAND "${CMAKE_COMMAND}" -E rm -rf "$<TARGET_BUNDLE_CONTENT_DIR:${PROJECT_NAME}>/Resources/models/${DEPTH_MODEL_NAME}.mlmodelc"
      COMMAND "${CMAKE_COMMAND}" -E copy_directory "${_compiled}"
              "$<TARGET_BUNDLE_CONTENT_DIR:${PROJECT_NAME}>/Resources/models/${DEPTH_MODEL_NAME}.mlmodelc"
      COMMENT "Bundling the depth model")
  else()
    message(WARNING "Depth model not found in models/. Run tools/fetch-depth-model.sh, or Depth Blur "
      "loads but passes the picture through.")
  endif()
endif()

if(CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(${PROJECT_NAME} PRIVATE -Wall -Wextra -Wno-unused-parameter)
endif()

# ---------------------------------------------------------------------------
# libobs
#
# 1. An OBS development install (obs-deps, Linux packages, or an OBS build
#    tree on CMAKE_PREFIX_PATH) provides the libobs CMake package.
# 2. Otherwise point OBS_SOURCE_DIR at an obs-studio source checkout for the
#    headers. On macOS the plugin then links against libobs.framework inside
#    OBS.app, or leaves libobs symbols to be resolved when OBS loads it.
# ---------------------------------------------------------------------------

find_package(libobs QUIET CONFIG)

if(TARGET OBS::libobs)
  find_package(obs-frontend-api REQUIRED CONFIG)
  target_link_libraries(${PROJECT_NAME} PRIVATE OBS::libobs OBS::obs-frontend-api)
else()
  set(OBS_SOURCE_DIR "" CACHE PATH "obs-studio source checkout, used for the libobs headers")
  if(NOT EXISTS "${OBS_SOURCE_DIR}/libobs/obs-module.h")
    message(FATAL_ERROR
      "libobs not found. Either add an OBS development install to CMAKE_PREFIX_PATH, "
      "or set -DOBS_SOURCE_DIR=/path/to/obs-studio (see README.md).")
  endif()

  configure_file(cmake/obsconfig.h.in "${CMAKE_CURRENT_BINARY_DIR}/generated/obsconfig.h" COPYONLY)

  find_path(SIMDE_INCLUDE_DIR simde/x86/sse2.h
    HINTS /opt/homebrew/include /usr/local/include
    DOC "SIMDe headers (brew install simde)")
  if(NOT SIMDE_INCLUDE_DIR)
    message(FATAL_ERROR "SIMDe headers not found. Install them with: brew install simde")
  endif()

  # The frontend API header moved in OBS 31.
  find_path(OBS_FRONTEND_API_INCLUDE_DIR obs-frontend-api.h
    PATHS "${OBS_SOURCE_DIR}/frontend/api" "${OBS_SOURCE_DIR}/UI/obs-frontend-api"
    NO_DEFAULT_PATH)
  if(NOT OBS_FRONTEND_API_INCLUDE_DIR)
    message(FATAL_ERROR "obs-frontend-api.h not found in OBS_SOURCE_DIR. Check out frontend/api too (see README.md).")
  endif()

  target_include_directories(${PROJECT_NAME} PRIVATE
    "${OBS_FRONTEND_API_INCLUDE_DIR}"
    "${OBS_SOURCE_DIR}/libobs"
    "${CMAKE_CURRENT_BINARY_DIR}/generated"
    "${SIMDE_INCLUDE_DIR}")

  if(APPLE)
    set(OBS_APP_PATH "/Applications/OBS.app" CACHE PATH "OBS.app to link libobs.framework from")
    set(_obs_frameworks "${OBS_APP_PATH}/Contents/Frameworks")
    if(EXISTS "${_obs_frameworks}/libobs.framework")
      message(STATUS "Linking against libobs.framework and obs-frontend-api in ${_obs_frameworks}")
      target_link_options(${PROJECT_NAME} PRIVATE "-F${_obs_frameworks}" "-Wl,-framework,libobs"
        "${_obs_frameworks}/obs-frontend-api.dylib")
    else()
      message(WARNING
        "OBS.app not found at ${OBS_APP_PATH}. Linking with -undefined dynamic_lookup, "
        "so libobs symbols are resolved when OBS loads the plugin.")
      target_link_options(${PROJECT_NAME} PRIVATE "-Wl,-undefined,dynamic_lookup")
    endif()
  else()
    find_library(LIBOBS_LIBRARY NAMES obs libobs REQUIRED)
    find_library(OBS_FRONTEND_API_LIBRARY NAMES obs-frontend-api REQUIRED)
    target_link_libraries(${PROJECT_NAME} PRIVATE "${LIBOBS_LIBRARY}" "${OBS_FRONTEND_API_LIBRARY}")
  endif()
endif()

# ---------------------------------------------------------------------------
# Packaging
# ---------------------------------------------------------------------------

file(GLOB_RECURSE PLUGIN_DATA RELATIVE "${CMAKE_CURRENT_SOURCE_DIR}/data" CONFIGURE_DEPENDS
  "${CMAKE_CURRENT_SOURCE_DIR}/data/*")

if(APPLE)
  # OBS on macOS loads <name>.plugin bundles and reads data from
  # Contents/Resources.
  foreach(_file IN LISTS PLUGIN_DATA)
    get_filename_component(_dir "${_file}" DIRECTORY)
    set(_src "${CMAKE_CURRENT_SOURCE_DIR}/data/${_file}")
    target_sources(${PROJECT_NAME} PRIVATE "${_src}")
    set_source_files_properties("${_src}" PROPERTIES MACOSX_PACKAGE_LOCATION "Resources/${_dir}")
  endforeach()

  set_target_properties(${PROJECT_NAME} PROPERTIES
    BUNDLE TRUE
    BUNDLE_EXTENSION plugin
    MACOSX_BUNDLE_BUNDLE_NAME "${PROJECT_NAME}"
    MACOSX_BUNDLE_GUI_IDENTIFIER "com.designbuff.obs-power-blur"
    MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}"
    MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}")

  install(TARGETS ${PROJECT_NAME} LIBRARY DESTINATION . BUNDLE DESTINATION .)
else()
  set_target_properties(${PROJECT_NAME} PROPERTIES PREFIX "")
  include(GNUInstallDirs)
  install(TARGETS ${PROJECT_NAME} LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}/obs-plugins")
  install(DIRECTORY data/ DESTINATION "${CMAKE_INSTALL_DATAROOTDIR}/obs/obs-plugins/${PROJECT_NAME}")
endif()
