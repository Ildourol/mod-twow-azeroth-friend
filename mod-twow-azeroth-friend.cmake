if(TORTOISE_MODULE_CMAKE_PHASE STREQUAL "DISCOVERY")
  # Core CMakeLists.txt already globs src/*.cpp and src/ include dirs via
  # CollectModuleSourceFiles / CollectModuleIncludeDirectories; do not duplicate
  # them in MODULE_EXTRA_SCRIPT_SOURCES.
elseif(TORTOISE_MODULE_CMAKE_PHASE STREQUAL "POST_TARGETS")
  set(_af_have_tortoisebots 0)
  set(_af_tortoisebots_root "")
  if(TORTOISE_CURRENT_MODULE_LINKAGE STREQUAL "static")
    if(DEFINED MODULES_ENABLED_MODULES)
      list(FIND MODULES_ENABLED_MODULES "TortoiseBots" _af_tb_idx)
      if(NOT _af_tb_idx EQUAL -1)
        set(_af_tb_linkage "${MODULE_TORTOISEBOTS}")
        if(_af_tb_linkage STREQUAL "default" OR NOT _af_tb_linkage)
          set(_af_tb_linkage "${MODULES_DEFAULT_LINKAGE}")
        endif()
        set(_af_tb_root "${CMAKE_SOURCE_DIR}/modules/TortoiseBots")
        if(_af_tb_linkage STREQUAL "static"
           AND EXISTS "${_af_tb_root}/TortoiseBots.cmake"
           AND EXISTS "${_af_tb_root}/ai/botpch.h"
           AND EXISTS "${_af_tb_root}/runtime/BotManager.h")
          set(_af_have_tortoisebots 1)
          set(_af_tortoisebots_root "${_af_tb_root}")
        endif()
      endif()
    endif()
  endif()

  if(TORTOISE_CURRENT_MODULE_LINKAGE STREQUAL "static" AND TARGET modules)
    set(_af_target modules)
  elseif(TORTOISE_CURRENT_MODULE_LINKAGE STREQUAL "dynamic")
    GetModuleProjectName("${TORTOISE_CURRENT_MODULE}" _af_project_name)
    if(_af_project_name AND TARGET "${_af_project_name}")
      set(_af_target "${_af_project_name}")
    endif()
  endif()

  if(_af_target AND TARGET "${_af_target}")
    # Scope module-only definitions and include paths to this module's sources.
    # Never add HAVE_TORTOISEBOTS to the shared `modules` target: other modules
    # test `#if defined(HAVE_TORTOISEBOTS)`, so defining it there (even as 0)
    # changes their compilation, and defining it as 1 leaks TortoiseBots headers.
    GetPathToModuleSource("${TORTOISE_CURRENT_MODULE}" _af_source_dir)
    CollectModuleSourceFiles("${_af_source_dir}" _af_module_sources)
    if(_af_module_sources)
      set(_af_compile_definitions "HAVE_TORTOISEBOTS=${_af_have_tortoisebots}")
      set(_af_module_include_dirs)
      if(_af_have_tortoisebots
         AND EXISTS "${_af_tortoisebots_root}/brain/CompanionActivity.h"
         AND EXISTS "${_af_tortoisebots_root}/brain/DriveEngine.h"
         AND EXISTS "${_af_tortoisebots_root}/brain/BrainTypes.h")
        list(APPEND _af_compile_definitions AZEROTH_FRIEND_HAS_COMPANION_BRAIN=1)
      else()
        list(APPEND _af_compile_definitions AZEROTH_FRIEND_HAS_COMPANION_BRAIN=0)
      endif()
      if(_af_have_tortoisebots)
        list(APPEND _af_module_include_dirs
          "${_af_tortoisebots_root}"
          "${_af_tortoisebots_root}/ai"
          "${_af_tortoisebots_root}/ai/playerbot"
          "${_af_tortoisebots_root}/ai/playerbot/strategy"
          "${_af_tortoisebots_root}/ai/playerbot/strategy/actions"
          "${_af_tortoisebots_root}/ai/playerbot/strategy/triggers"
          "${_af_tortoisebots_root}/ai/playerbot/strategy/values"
          "${_af_tortoisebots_root}/host"
          "${_af_tortoisebots_root}/runtime")
      endif()
      if(WIN32)
        list(APPEND _af_compile_definitions ZLIB_INTERNAL)
        list(APPEND _af_module_include_dirs
          "${CMAKE_SOURCE_DIR}/dep/windows/include/zlib"
          "${CMAKE_SOURCE_DIR}/dep/windows/include"
          "${CMAKE_SOURCE_DIR}/dep/include-windows")
      elseif(OPENSSL_INCLUDE_DIR)
        list(APPEND _af_module_include_dirs "${OPENSSL_INCLUDE_DIR}")
      endif()
      set_source_files_properties(${_af_module_sources} PROPERTIES
        COMPILE_DEFINITIONS "${_af_compile_definitions}"
        INCLUDE_DIRECTORIES "${_af_module_include_dirs}")
    endif()

    target_compile_features("${_af_target}" PRIVATE cxx_std_17)
    if(WIN32)
      target_link_libraries("${_af_target}" PUBLIC winhttp)
      if(OPENSSL_DEBUG_LIBRARIES)
        target_link_libraries("${_af_target}" PUBLIC
          $<$<CONFIG:Debug>:${OPENSSL_DEBUG_LIBRARIES}>
          $<$<NOT:$<CONFIG:Debug>>:${OPENSSL_LIBRARIES}>)
      elseif(OPENSSL_LIBRARIES)
        target_link_libraries("${_af_target}" PUBLIC ${OPENSSL_LIBRARIES})
      endif()
    else()
      if(OPENSSL_LIBRARIES)
        target_link_libraries("${_af_target}" PUBLIC ${OPENSSL_LIBRARIES})
      endif()
      if(OPENSSL_EXTRA_LIBRARIES)
        target_link_libraries("${_af_target}" PUBLIC ${OPENSSL_EXTRA_LIBRARIES})
      endif()
    endif()
  endif()
endif()
