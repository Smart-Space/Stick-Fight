cmake_minimum_required(VERSION 3.24)

project(StickFight LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/$<CONFIG>")
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

include(FetchContent)

# --- Third-party dependencies -------------------------------------------------
set(BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(BUILD_GAMES OFF CACHE BOOL "" FORCE)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(JSON_BuildTests OFF CACHE BOOL "" FORCE)
set(JSON_Install OFF CACHE BOOL "" FORCE)

# Official upstream repos, pinned to fixed tags/branches for reproducible builds.
FetchContent_Declare(
  raylib
  GIT_REPOSITORY https://github.com/raysan5/raylib.git
  GIT_TAG 5.5
  GIT_SHALLOW TRUE
)
FetchContent_Declare(
  imgui
  GIT_REPOSITORY https://github.com/ocornut/imgui.git
  GIT_TAG v1.92.7-docking
  GIT_SHALLOW TRUE
)
FetchContent_Declare(
  rlimgui
  GIT_REPOSITORY https://github.com/raylib-extras/rlImGui.git
  GIT_TAG RL55ImGui19207
  GIT_SHALLOW TRUE
)
FetchContent_Declare(
  nlohmann_json
  GIT_REPOSITORY https://github.com/nlohmann/json.git
  GIT_TAG v3.11.3
  GIT_SHALLOW TRUE
)

# Third-party projects still declare old cmake_minimum_required versions;
# allow them to configure under CMake 4.x.
set(CMAKE_POLICY_VERSION_MINIMUM 3.5 CACHE STRING "Compatibility minimum for third-party CMake files" FORCE)

FetchContent_MakeAvailable(raylib imgui rlimgui nlohmann_json)

if(MSVC)
  foreach(sf_thirdparty raylib glfw)
    if(TARGET ${sf_thirdparty})
      target_compile_options(${sf_thirdparty} PRIVATE "$<$<CONFIG:Release>:/GL>")
    endif()
  endforeach()
endif()

# --- Compiler flags (our code only; /fp:precise keeps float deterministic) ----
function(sf_set_target_flags target)
  if(MSVC)
    target_compile_options(${target} PRIVATE /W4 /fp:precise /permissive- /utf-8 /Zc:__cplusplus)
    target_compile_definitions(${target} PRIVATE NOMINMAX _CRT_SECURE_NO_WARNINGS)
    target_compile_options(${target} PRIVATE "$<$<CONFIG:Release>:/GL>")
  else()
    target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -fno-fast-math)
  endif()
endfunction()

function(sf_set_release_link_flags target)
  if(MSVC)
    target_link_options(${target} PRIVATE
      "$<$<CONFIG:Release>:/OPT:REF>"
      "$<$<CONFIG:Release>:/OPT:ICF>"
      "$<$<CONFIG:Release>:/LTCG>"
    )
  endif()
endfunction()

# --- imgui + rlImGui static library ------------------------------------------
add_library(stickfight_imgui STATIC
  "${imgui_SOURCE_DIR}/imgui.cpp"
  "${imgui_SOURCE_DIR}/imgui_draw.cpp"
  "${imgui_SOURCE_DIR}/imgui_tables.cpp"
  "${imgui_SOURCE_DIR}/imgui_widgets.cpp"
  "${rlimgui_SOURCE_DIR}/rlImGui.cpp"
)
target_include_directories(stickfight_imgui PUBLIC
  "${imgui_SOURCE_DIR}"
  "${rlimgui_SOURCE_DIR}"
)
target_compile_definitions(stickfight_imgui PUBLIC
  IMGUI_DISABLE_OBSOLETE_FUNCTIONS
  IMGUI_DISABLE_OBSOLETE_KEYIO
)
target_link_libraries(stickfight_imgui PUBLIC raylib)

# --- Simulation static library (must NOT include raylib) ---------------------
add_library(stickfight_sim STATIC
  src/sim/unity.cpp
)
target_include_directories(stickfight_sim PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(stickfight_sim PUBLIC nlohmann_json::nlohmann_json)
sf_set_target_flags(stickfight_sim)

# --- D11 default Bot dynamic module ------------------------------------------
# Loaded at runtime from <exe dir>/bots/default_bot.dll; replaceable by any
# module implementing the C ABI in src/sim/bot_api.h.
add_library(stickfight_bot_default SHARED
  src/bot_default/bot_default.cpp
)
target_include_directories(stickfight_bot_default PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_compile_definitions(stickfight_bot_default PRIVATE SF_BOT_BUILD=1)
set_target_properties(stickfight_bot_default PROPERTIES
  PREFIX ""
  OUTPUT_NAME "default_bot"
  RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/$<CONFIG>/bots"
  LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/$<CONFIG>/bots"
  ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib/$<CONFIG>"
)
sf_set_target_flags(stickfight_bot_default)
sf_set_release_link_flags(stickfight_bot_default)

# --- D12 advanced Bot dynamic module -------------------
# Outputs bots/bot_advance2.dll; selectable in the Debug bot-module dropdown.
add_library(stickfight_bot_advance2 SHARED
  src/bot_advance2/bot_advance2.cpp
)
target_include_directories(stickfight_bot_advance2 PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_compile_definitions(stickfight_bot_advance2 PRIVATE SF_BOT_BUILD=1)
set_target_properties(stickfight_bot_advance2 PROPERTIES
  PREFIX ""
  OUTPUT_NAME "bot_advance2"
  RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/$<CONFIG>/bots"
  LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/$<CONFIG>/bots"
  ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib/$<CONFIG>"
)
sf_set_target_flags(stickfight_bot_advance2)
sf_set_release_link_flags(stickfight_bot_advance2)

# --- D14 bot_master realtime search bot --------------------------------------
add_library(stickfight_bot_master SHARED
  src/bot_master/bot_master.cpp
)
target_include_directories(stickfight_bot_master PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_compile_definitions(stickfight_bot_master PRIVATE SF_BOT_BUILD=1)
target_link_libraries(stickfight_bot_master PRIVATE stickfight_sim)
set_target_properties(stickfight_bot_master PROPERTIES
  PREFIX ""
  OUTPUT_NAME "bot_master"
  RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/$<CONFIG>/bots"
  LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/$<CONFIG>/bots"
  ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib/$<CONFIG>"
)
sf_set_target_flags(stickfight_bot_master)
sf_set_release_link_flags(stickfight_bot_master)

# --- Headless weapon balance benchmark tool ----------------------------------
# Runs deterministic bot-vs-bot matches without raylib and reports win score,
# Wilson CI, Bradley-Terry rating, matchup matrix and process metrics.
add_executable(StickFightBalance
  tools/balance/balance_main.cpp
  src/front/bot_host.cpp
)
target_include_directories(StickFightBalance PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(StickFightBalance PRIVATE stickfight_sim ${CMAKE_DL_LIBS})
add_dependencies(StickFightBalance stickfight_bot_default stickfight_bot_advance2 stickfight_bot_master)
sf_set_target_flags(StickFightBalance)
sf_set_release_link_flags(StickFightBalance)
if(WIN32)
  target_link_libraries(StickFightBalance PRIVATE ws2_32)
endif()

# --- Game executable ----------------------------------------------------------
add_executable(StickFight
  src/main.cpp
  src/front/unity.cpp
  src/front/bot_host.cpp
)
target_include_directories(StickFight PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(StickFight PRIVATE stickfight_sim stickfight_imgui raylib ${CMAKE_DL_LIBS})
if(WIN32)
  target_link_libraries(StickFight PRIVATE ws2_32 imm32 shell32)
endif()
add_dependencies(StickFight stickfight_bot_default stickfight_bot_advance2 stickfight_bot_master)
sf_set_target_flags(StickFight)
sf_set_release_link_flags(StickFight)
# The F1 debug/tuning panel and ImGui integration exist only in Debug builds.
target_compile_definitions(StickFight PRIVATE
  $<$<CONFIG:Debug>:SF_DEBUG_UI=1>
)

if(WIN32)
  if(MSVC)
    target_link_options(StickFight PRIVATE
      "$<$<CONFIG:Release>:/SUBSYSTEM:WINDOWS>"
      "$<$<CONFIG:Release>:/ENTRY:mainCRTStartup>"
    )
  else()
    target_link_options(StickFight PRIVATE "$<$<CONFIG:Release>:-mwindows>")
  endif()
endif()

# Windows: embed assets/icon.ico as the executable icon (Explorer / taskbar / Alt-Tab).
# rc.exe resolves relative paths against the build directory, so bake in an absolute path.
if(WIN32)
  file(TO_CMAKE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/assets/icon.ico" SF_ICON_PATH)
  configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/src/win_icon.rc.in"
    "${CMAKE_CURRENT_BINARY_DIR}/win_icon.rc"
    @ONLY
  )
  target_sources(StickFight PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/win_icon.rc")
endif()

# Run from the exe directory (assets/ and config/ are copied next to the exe).
set_target_properties(StickFight PROPERTIES
  VS_DEBUGGER_WORKING_DIRECTORY "$<TARGET_FILE_DIR:StickFight>"
)

# Copy runtime data next to the executable. Re-run build after editing assets/config.
add_custom_command(TARGET StickFight POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_directory
          "${CMAKE_CURRENT_SOURCE_DIR}/assets"
          "$<TARGET_FILE_DIR:StickFight>/assets"
  COMMAND ${CMAKE_COMMAND} -E copy_directory
          "${CMAKE_CURRENT_SOURCE_DIR}/config"
          "$<TARGET_FILE_DIR:StickFight>/config"
  COMMENT "Copying assets/ and config/ next to StickFight"
)
