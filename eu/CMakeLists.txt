cmake_minimum_required(VERSION 3.20)

project(Thermic64Recomp
    VERSION 0.1.1
    DESCRIPTION "Native PC build of the European version via static recompilation"
    LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 11)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "" FORCE)
endif()

option(PW64_WITH_RUNTIME    "Link ultramodern + librecomp + RT64" ON)
option(PW64_WITH_RECOMPILED "Compile generated code in eu/RecompiledFuncs/" ON)
option(PW64_WITH_FRONTEND   "Link RecompFrontend for menus and input" ON)
option(PW64_WITH_PATCHES    "Link recompiled C patches in eu/RecompiledPatches/" ON)

if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    message(WARNING "Building with GCC; Clang is strongly recommended for N64Recomp output.")
endif()

if(MSVC)
    add_compile_options(/utf-8)
endif()

get_filename_component(PW64_ROOT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)
set(PW64_LIB_DIR "${PW64_ROOT_DIR}/lib")
set(PW64_EU_DIR "${CMAKE_CURRENT_SOURCE_DIR}")

if(NOT WIN32)
    find_package(SDL2 REQUIRED)
endif()

if(PW64_WITH_RUNTIME)
    if(NOT EXISTS "${PW64_LIB_DIR}/RT64/CMakeLists.txt")
        message(FATAL_ERROR "Submodules are missing. Run: git submodule update --init --recursive")
    endif()

    set(RT64_STATIC ON CACHE BOOL "" FORCE)
    if(UNIX AND NOT APPLE)
        set(RT64_SDL_WINDOW_VULKAN ON CACHE BOOL "" FORCE)
        add_compile_definitions(PLUME_SDL_VULKAN_ENABLED RT64_SDL_WINDOW_VULKAN)
    endif()

    add_subdirectory("${PW64_LIB_DIR}/RT64" "${CMAKE_CURRENT_BINARY_DIR}/lib/RT64" EXCLUDE_FROM_ALL)
    add_subdirectory("${PW64_LIB_DIR}/N64ModernRuntime" "${CMAKE_CURRENT_BINARY_DIR}/lib/N64ModernRuntime" EXCLUDE_FROM_ALL)
endif()

if(PW64_WITH_FRONTEND)
    set(PW64_RT64_DIR "${PW64_LIB_DIR}/RT64")
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64)$")
        set(PW64_DXC_ARCH arm64)
    else()
        set(PW64_DXC_ARCH x64)
    endif()
    if(WIN32)
        # As in ../CMakeLists.txt: RecompFrontend takes SDL2 from the copy RT64
        # vendors, and that SDL 2.26 needs the prefetch guard with current Clang.
        set(sdl2_SOURCE_DIR "${PW64_RT64_DIR}/src/contrib/mupen64plus-win32-deps/SDL2-2.26.3")
        add_compile_definitions(__PRFCHWINTRIN_H)
        set(DXC "${PW64_RT64_DIR}/src/contrib/dxc/bin/x64/dxc.exe")
    else()
        set(DXC "${CMAKE_COMMAND}" -E env
            "LD_LIBRARY_PATH=${PW64_RT64_DIR}/src/contrib/dxc/lib/${PW64_DXC_ARCH}"
            "${PW64_RT64_DIR}/src/contrib/dxc/bin/${PW64_DXC_ARCH}/dxc-linux")
    endif()
    set(DXC_COMMON_OPTS "-I${PW64_RT64_DIR}/src")
    set(DXC_DXIL_OPTS "-Wno-ignored-attributes")
    set(DXC_SPV_OPTS "-spirv" "-fspv-target-env=vulkan1.0" "-fvk-use-dx-layout")
    set(DXC_PS_OPTS "${DXC_COMMON_OPTS}" "-E" "PSMain" "-T ps_6_3")
    set(DXC_VS_OPTS "${DXC_COMMON_OPTS}" "-E" "VSMain" "-T vs_6_3" "-fvk-invert-y")

    set(RECOMP_FRONTEND_N64MODERNRUNTIME_PATH "${PW64_LIB_DIR}/N64ModernRuntime" CACHE PATH "" FORCE)
    set(RECOMP_FRONTEND_RT64_PATH "${PW64_LIB_DIR}/RT64" CACHE PATH "" FORCE)
    add_subdirectory("${PW64_LIB_DIR}/RecompFrontend" "${CMAKE_CURRENT_BINARY_DIR}/lib/RecompFrontend" EXCLUDE_FROM_ALL)
endif()

# ---------------------------------------------------------------------------
#  EU-adapted copies of the few upstream sources that contain US-specific
#  RAM addresses or relative RecompiledFuncs/RecompiledPatches includes.
#  This keeps every upstream file in ../src/ completely untouched.
# ---------------------------------------------------------------------------
set(PW64_GEN_SRC "${CMAKE_CURRENT_BINARY_DIR}/gen_src")
file(MAKE_DIRECTORY "${PW64_GEN_SRC}")

function(pw64_eu_adapt_file src_file out_file old_str new_str)
    file(READ "${src_file}" _content)
    string(FIND "${_content}" "${old_str}" _pos)
    if(_pos EQUAL -1)
        message(FATAL_ERROR "EU adapter expected '${old_str}' in ${src_file} -- upstream changed, please update eu/CMakeLists.txt")
    endif()
    string(REPLACE "${old_str}" "${new_str}" _content "${_content}")
    file(WRITE "${out_file}" "${_content}")
endfunction()

pw64_eu_adapt_file(
    "${PW64_ROOT_DIR}/src/rom.cpp"
    "${PW64_GEN_SRC}/rom.cpp"
    "expected 'E' (USA)"
    "expected 'P' (Europe)")

pw64_eu_adapt_file(
    "${PW64_ROOT_DIR}/src/callbacks.cpp"
    "${PW64_GEN_SRC}/callbacks.cpp"
    "constexpr uint32_t kAspMainTextStart = 0x80247E60;"
    "constexpr uint32_t kAspMainTextStart = 0x80247EE0;")

pw64_eu_adapt_file(
    "${PW64_GEN_SRC}/callbacks.cpp"
    "${PW64_GEN_SRC}/callbacks.cpp"
    "#include \"pw64/callbacks.h\""
    "#include \"pw64/callbacks.h\"\n#include \"pw64/splitscreen.h\"")

pw64_eu_adapt_file(
    "${PW64_GEN_SRC}/callbacks.cpp"
    "${PW64_GEN_SRC}/callbacks.cpp"
    "    if (controller_num != 0) {\n        return false;\n    }\n\n    uint16_t pressed = 0;\n    float stick_x = 0.0f;\n    float stick_y = 0.0f;\n\n    // While a menu has input, the game gets none."
    "    if (pw64::splitscreen::is_enabled() && (pw64::splitscreen::pads_separate() || controller_num != 0)) {\n        if (controller_num != 0 && controller_num != 1) {\n            return false;\n        }\n        uint16_t pressed = 0;\n        float stick_x = 0.0f;\n        float stick_y = 0.0f;\n        if (!pw64::frontend::capturing_input()) {\n            pw64::splitscreen::get_input(controller_num, &pressed, &stick_x, &stick_y);\n            {\n                uint16_t scripted_buttons = 0;\n                float scripted_x = 0.0f;\n                float scripted_y = 0.0f;\n                pw64::input_script_state(controller_num, &scripted_buttons, &scripted_x, &scripted_y);\n                pressed |= scripted_buttons;\n                if (scripted_x != 0.0f) { stick_x = scripted_x / kN64Range; }\n                if (scripted_y != 0.0f) { stick_y = scripted_y / kN64Range; }\n            }\n        }\n        *buttons = pressed;\n        *x = stick_x;\n        *y = stick_y;\n        return true;\n    }\n\n    if (controller_num != 0) {\n        return false;\n    }\n\n    uint16_t pressed = 0;\n    float stick_x = 0.0f;\n    float stick_y = 0.0f;\n\n    // While a menu has input, the game gets none.")

pw64_eu_adapt_file(
    "${PW64_GEN_SRC}/callbacks.cpp"
    "${PW64_GEN_SRC}/callbacks.cpp"
    "    if (controller_num == 0) {\n        return { ultramodern::input::Device::Controller, ultramodern::input::Pak::None };\n    }\n#else"
    "    if (controller_num == 0 || controller_num == 1) {\n        return { ultramodern::input::Device::Controller, ultramodern::input::Pak::None };\n    }\n#else")

pw64_eu_adapt_file(
    "${PW64_ROOT_DIR}/src/frontend.cpp"
    "${PW64_GEN_SRC}/frontend.cpp"
    "#include \"pw64/rom.h\""
    "#include \"pw64/rom.h\"\n#include \"pw64/splitscreen.h\"\n#include \"pw64/online.h\"")

pw64_eu_adapt_file(
    "${PW64_GEN_SRC}/frontend.cpp"
    "${PW64_GEN_SRC}/frontend.cpp"
    "    recompui::config::create_general_tab(general);"
    "    auto& general_cfg = recompui::config::create_general_tab(general);\n    general_cfg.add_bool_option(\n        \"splitscreen_2p\", \"2-Player Split-Screen\",\n        \"Top/bottom 2P split-screen for all 7 vehicles (Hang Glider, Rocket Belt, Gyrocopter, Cannonball, Sky Diving, Birdman, Jumble Hopper). Uses Pad 1 + Pad 2 (or WASD + Space for P2).\",\n        pw64::splitscreen::is_enabled());\n    general_cfg.add_option_change_callback(\n        \"splitscreen_2p\",\n        [](recomp::config::ConfigValueVariant value, recomp::config::ConfigValueVariant,\n           recomp::config::OptionChangeContext) {\n            if (const bool* enabled = std::get_if<bool>(&value)) {\n                const char* env = std::getenv(\"PW64_SPLIT\");\n                if (env != nullptr && env[0] != '\\0') {\n                    pw64::splitscreen::set_enabled(std::string_view(env) != \"0\");\n                } else {\n                    pw64::splitscreen::set_enabled(*enabled);\n                }\n            }\n        });\n    general_cfg.add_enum_option(\n        \"splitscreen_collision\", \"2P Player Collision\",\n        \"Controls what happens when Player 1 and Player 2 touch in 2-Player Split-Screen or Online Multiplayer: Off (ghost through), Bounce (elastic knockback, default), or Crash (hard impact).\",\n        {\n            { 0u, \"off\", \"Off\" },\n            { 1u, \"bounce\", \"Bounce\" },\n            { 2u, \"crash\", \"Crash\" },\n        },\n        static_cast<uint32_t>(pw64::splitscreen::get_collision_mode()));\n    general_cfg.add_option_change_callback(\n        \"splitscreen_collision\",\n        [](recomp::config::ConfigValueVariant value, recomp::config::ConfigValueVariant,\n           recomp::config::OptionChangeContext) {\n            if (const uint32_t* mode = std::get_if<uint32_t>(&value)) {\n                const char* env = std::getenv(\"PW64_SPLIT_COLLISION\");\n                if (env != nullptr && env[0] != '\\0') {\n                    uint32_t ov = 1u;\n                    if (std::string_view(env) == \"0\" || std::string_view(env) == \"off\") ov = 0u;\n                    else if (std::string_view(env) == \"2\" || std::string_view(env) == \"crash\") ov = 2u;\n                    pw64::splitscreen::set_collision_mode(static_cast<pw64::splitscreen::CollisionMode>(ov));\n                } else {\n                    pw64::splitscreen::set_collision_mode(static_cast<pw64::splitscreen::CollisionMode>(*mode));\n                }\n            }\n        });\n    auto& online_cfg = recompui::config::create_config_tab(\"Online\", \"online\", false);\n    online_cfg.add_string_option(\n        \"online_relay_server\", \"Online Relay Server (host:port)\",\n        \"UDP relay server address used for 6-character Internet lobby codes (e.g. relay.example.com:46464 or 127.0.0.1:46464). Can also be overridden with THERMIC64_ONLINE_RELAY.\",\n        pw64::online::get_relay_server());\n    online_cfg.add_option_change_callback(\n        \"online_relay_server\",\n        [](recomp::config::ConfigValueVariant value, recomp::config::ConfigValueVariant,\n           recomp::config::OptionChangeContext) {\n            if (const std::string* addr = std::get_if<std::string>(&value)) {\n                const char* env = std::getenv(\"THERMIC64_ONLINE_RELAY\");\n                if (env != nullptr && env[0] != '\\0') {\n                    pw64::online::set_relay_server(env);\n                } else if (!addr->empty()) {\n                    pw64::online::set_relay_server(*addr);\n                }\n            }\n        });")

pw64_eu_adapt_file(
    "${PW64_ROOT_DIR}/src/testdrive.cpp"
    "${PW64_GEN_SRC}/testdrive.cpp"
    "constexpr uint32_t kGameBlock   = 0x80362698;"
    "constexpr uint32_t kGameBlock   = 0x803667F8;")


pw64_eu_adapt_file(
    "${PW64_ROOT_DIR}/src/main.cpp"
    "${PW64_GEN_SRC}/main.cpp"
    "    if (rom_path != nullptr) {\n        recomp::start_game(std::u8string{pw64::kGameId}, std::string{});\n    }"
    "    bool force_launcher = false;\n    for (int i = 1; i < argc; ++i) {\n        if (std::string(argv[i]) == \"--launcher\") { force_launcher = true; }\n    }\n    if (rom_path != nullptr) {\n        recomp::start_game(std::u8string{pw64::kGameId}, std::string{});\n    } else if (!force_launcher) {\n        recomp::check_all_stored_roms();\n        if (recomp::is_rom_valid(std::u8string{pw64::kGameId})) {\n            std::fprintf(stderr, \"[pw64] stored EU ROM found; starting game directly (pass --launcher to open menu)\\n\");\n            std::fflush(stderr);\n            recomp::start_game(std::u8string{pw64::kGameId}, std::string{});\n        }\n    }")

# Also let --launcher enter run(argc, argv, nullptr) instead of printing usage
pw64_eu_adapt_file(
    "${PW64_GEN_SRC}/main.cpp"
    "${PW64_GEN_SRC}/main.cpp"
    "    if (!command.empty() && command[0] == '-') {"
    "    if (command == \"--launcher\") {\n#if PW64_WITH_FRONTEND && PW64_WITH_RUNTIME && PW64_WITH_RECOMPILED\n        return run(argc, argv, nullptr);\n#endif\n    }\n    if (!command.empty() && command[0] == '-') {")

pw64_eu_adapt_file(
    "${PW64_ROOT_DIR}/src/sections.cpp"
    "${PW64_GEN_SRC}/sections.cpp"
    "#include \"../RecompiledFuncs/recomp_overlays.inl\""
    "#include \"${PW64_EU_DIR}/RecompiledFuncs/recomp_overlays.inl\"")

# Name of this project instead of the base project's: window title, menu,
# --version, program id, folder for settings and saves, and log file.
foreach(_named callbacks.cpp frontend.cpp main.cpp)
    pw64_eu_adapt_file(
        "${PW64_GEN_SRC}/${_named}"
        "${PW64_GEN_SRC}/${_named}"
        "Pilotwings 64: Recompiled"
        "Thermic64: Recompiled")
endforeach()

# The base project's program id.
set(_base_id "Pilotwings64Recomp")
pw64_eu_adapt_file(
    "${PW64_ROOT_DIR}/src/renderer.cpp"
    "${PW64_GEN_SRC}/renderer.cpp"
    "\"${_base_id}\""
    "\"Thermic64Recomp\"")

foreach(_named frontend.cpp main.cpp)
    pw64_eu_adapt_file(
        "${PW64_GEN_SRC}/${_named}"
        "${PW64_GEN_SRC}/${_named}"
        "${_base_id}"
        "Thermic64Recomp")
endforeach()

pw64_eu_adapt_file(
    "${PW64_GEN_SRC}/main.cpp"
    "${PW64_GEN_SRC}/main.cpp"
    "pw64.log"
    "thermic64.log")

pw64_eu_adapt_file(
    "${PW64_GEN_SRC}/main.cpp"
    "${PW64_GEN_SRC}/main.cpp"
    "Pilotwings 64 (USA) dump."
    "European-version dump.")

if(PW64_WITH_PATCHES)
    file(READ "${PW64_ROOT_DIR}/src/register_patches.cpp" _reg_content)
    string(REPLACE "../RecompiledPatches/" "${PW64_EU_DIR}/RecompiledPatches/" _reg_content "${_reg_content}")
    file(WRITE "${PW64_GEN_SRC}/register_patches.cpp" "${_reg_content}")
else()
    file(WRITE "${PW64_GEN_SRC}/register_patches.cpp"
        "namespace pw64 {\nvoid register_patches() {}\nvoid register_patched_addresses() {}\n}\n")
endif()

# ---------------------------------------------------------------------------
#  Recompiled EU game code
# ---------------------------------------------------------------------------
if(PW64_WITH_RECOMPILED)
    file(GLOB PW64_RECOMPILED_SOURCES CONFIGURE_DEPENDS
        "${PW64_EU_DIR}/RecompiledFuncs/*.c")

    if(NOT PW64_RECOMPILED_SOURCES)
        message(FATAL_ERROR "eu/RecompiledFuncs/ is empty. Run eu/tools/recompile_eu.sh first.")
    endif()

    set(PW64_RSP_SOURCE "${PW64_EU_DIR}/RecompiledFuncs/aspMain_rsp.cpp")
    if(EXISTS "${PW64_RSP_SOURCE}")
        list(APPEND PW64_RECOMPILED_SOURCES "${PW64_RSP_SOURCE}")
        if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|i.86)$")
            if(MSVC)
                set_source_files_properties("${PW64_RSP_SOURCE}" PROPERTIES
                    COMPILE_OPTIONS "/clang:-mssse3;/clang:-msse4.1")
            else()
                set_source_files_properties("${PW64_RSP_SOURCE}" PROPERTIES
                    COMPILE_OPTIONS "-mssse3;-msse4.1")
            endif()
        endif()
    endif()

    add_library(pw64_recompiled STATIC ${PW64_RECOMPILED_SOURCES})
    target_include_directories(pw64_recompiled PUBLIC
        "${PW64_EU_DIR}/include"
        "${PW64_ROOT_DIR}/include"
        "${PW64_LIB_DIR}/N64ModernRuntime/N64Recomp/include"
        "${PW64_LIB_DIR}/N64ModernRuntime/librecomp/include"
        "${PW64_LIB_DIR}/N64ModernRuntime/ultramodern/include"
        "${PW64_LIB_DIR}/N64ModernRuntime/thirdparty/sse2neon"
        "${PW64_EU_DIR}/RecompiledFuncs")
    if(MSVC)
        target_compile_options(pw64_recompiled PRIVATE /w)
    else()
        target_compile_options(pw64_recompiled PRIVATE -fno-strict-aliasing -fwrapv -w)
    endif()
endif()

# ---------------------------------------------------------------------------
#  Executable
# ---------------------------------------------------------------------------
# Upstream's crash handler covers Windows only; eu/ has the Linux one.
if(WIN32)
    set(PW64_CRASH_SOURCE "${PW64_ROOT_DIR}/src/crash_handler.cpp")
else()
    set(PW64_CRASH_SOURCE "${PW64_EU_DIR}/src/crash_handler_linux.cpp")
endif()

set(PW64_SOURCES
    "${PW64_GEN_SRC}/main.cpp"
    "${PW64_GEN_SRC}/rom.cpp"
    "${PW64_CRASH_SOURCE}")

if(PW64_WITH_RUNTIME AND PW64_WITH_RECOMPILED)
    list(APPEND PW64_SOURCES
        "${PW64_GEN_SRC}/renderer.cpp"
        "${PW64_GEN_SRC}/callbacks.cpp"
        "${PW64_GEN_SRC}/sections.cpp"
        "${PW64_ROOT_DIR}/src/libultra_stubs.cpp"
        "${PW64_GEN_SRC}/testdrive.cpp"
        "${PW64_ROOT_DIR}/src/audiodiag.cpp"
        "${PW64_ROOT_DIR}/src/resample.cpp"
        "${PW64_GEN_SRC}/register_patches.cpp"
        "${PW64_ROOT_DIR}/src/patch_host.cpp")

    if(PW64_WITH_PATCHES)
        set(PW64_PATCH_C "${PW64_EU_DIR}/RecompiledPatches/patches.c")
        set(PW64_PATCH_BIN_C "${PW64_EU_DIR}/RecompiledPatches/patches_bin.c")
        if(NOT EXISTS "${PW64_PATCH_C}" OR NOT EXISTS "${PW64_PATCH_BIN_C}")
            message(FATAL_ERROR "eu/RecompiledPatches/ is missing. Run eu/tools/build_patches_eu.py first, or pass -DPW64_WITH_PATCHES=OFF.")
        endif()
        list(APPEND PW64_SOURCES "${PW64_PATCH_C}" "${PW64_PATCH_BIN_C}")
        if(MSVC)
            set_source_files_properties("${PW64_PATCH_C}" PROPERTIES COMPILE_OPTIONS "/w")
        else()
            set_source_files_properties("${PW64_PATCH_C}" PROPERTIES
                COMPILE_OPTIONS "-fno-strict-aliasing;-fwrapv;-w")
        endif()
    endif()

    if(PW64_WITH_FRONTEND)
        list(APPEND PW64_SOURCES "${PW64_GEN_SRC}/frontend.cpp")
    endif()
    list(APPEND PW64_SOURCES
        "${PW64_EU_DIR}/src/splitscreen_host.cpp"
        "${PW64_EU_DIR}/src/online_host.cpp")
endif()

include("${PW64_EU_DIR}/cmake/gfx_modern.cmake")

if(WIN32)
    enable_language(RC)
    list(APPEND PW64_SOURCES "${PW64_ROOT_DIR}/src/app.rc")
    set_source_files_properties("${PW64_ROOT_DIR}/src/app.rc" PROPERTIES
        OBJECT_DEPENDS "${PW64_ROOT_DIR}/assets/AppIcon.ico")
endif()

add_executable(Thermic64Recomp ${PW64_SOURCES})
if(UNIX AND NOT APPLE)
    target_link_options(Thermic64Recomp PRIVATE -rdynamic)
    target_link_libraries(Thermic64Recomp PRIVATE dl)
endif()

set(PW64_ASSET_DIR "$<TARGET_FILE_DIR:Thermic64Recomp>/assets")

# eu/include FIRST so eu/include/pw64/rom.h overrides ../include/pw64/rom.h
target_include_directories(Thermic64Recomp PRIVATE
    "${PW64_EU_DIR}/include"
    "${PW64_ROOT_DIR}/include")

target_compile_definitions(Thermic64Recomp PRIVATE
    PW64_VERSION="${PROJECT_VERSION}-eu"
    PW64_VERSION_MAJOR=${PROJECT_VERSION_MAJOR}
    PW64_VERSION_MINOR=${PROJECT_VERSION_MINOR}
    PW64_VERSION_PATCH=${PROJECT_VERSION_PATCH})

if(NOT WIN32)
    if(TARGET SDL2::SDL2)
        target_link_libraries(Thermic64Recomp PRIVATE SDL2::SDL2)
    else()
        target_include_directories(Thermic64Recomp PRIVATE ${SDL2_INCLUDE_DIRS})
        target_link_libraries(Thermic64Recomp PRIVATE ${SDL2_LIBRARIES})
    endif()
endif()

if(PW64_WITH_RUNTIME)
    target_link_libraries(Thermic64Recomp PRIVATE rt64 ultramodern librecomp)
    target_compile_definitions(Thermic64Recomp PRIVATE
        PW64_WITH_RUNTIME=1
        HLSL_CPU
        FFX_GCC
        IMGUI_IMPL_VULKAN_NO_PROTOTYPES)
    target_include_directories(Thermic64Recomp PRIVATE
        "${PW64_LIB_DIR}/RT64/include"
        "${PW64_LIB_DIR}/RT64/src"
        "${PW64_LIB_DIR}/RT64/src/contrib"
        "${PW64_LIB_DIR}/RT64/src/contrib/plume"
        "${PW64_LIB_DIR}/RT64/src/contrib/imgui"
        "${PW64_LIB_DIR}/RT64/src/contrib/hlslpp/include"
        "${PW64_LIB_DIR}/RT64/src/contrib/mupen64plus-core/src/api"
        "${PW64_LIB_DIR}/RT64/src/contrib/nativefiledialog-extended/src/include"
        "${PW64_LIB_DIR}/N64ModernRuntime/N64Recomp/include"
        "${PW64_LIB_DIR}/N64ModernRuntime/librecomp/include"
        "${PW64_LIB_DIR}/N64ModernRuntime/ultramodern/include"
        "${PW64_EU_DIR}/RecompiledFuncs")
endif()

# Windows specifics, mirroring ../CMakeLists.txt (see there for the reasons),
# plus Winsock for the online mode.
if(PW64_WITH_RUNTIME AND WIN32)
    set(PW64_SDL2_DIR "${PW64_LIB_DIR}/RT64/src/contrib/mupen64plus-win32-deps/SDL2-2.26.3")
    target_compile_definitions(Thermic64Recomp PRIVATE NOMINMAX __PRFCHWINTRIN_H)
    target_include_directories(Thermic64Recomp PRIVATE
        "${PW64_SDL2_DIR}/include"
        "${PW64_LIB_DIR}/RT64/src/contrib/dxc/inc")
    target_link_directories(Thermic64Recomp PRIVATE "${PW64_SDL2_DIR}/lib/x64")
    target_link_libraries(Thermic64Recomp PRIVATE dbghelp ws2_32)
    target_link_options(Thermic64Recomp PRIVATE /ignore:4099)
    add_custom_command(TARGET Thermic64Recomp POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${PW64_SDL2_DIR}/lib/x64/SDL2.dll"
                "${PW64_LIB_DIR}/RT64/src/contrib/dxc/bin/x64/dxcompiler.dll"
                "${PW64_LIB_DIR}/RT64/src/contrib/dxc/bin/x64/dxil.dll"
                "$<TARGET_FILE_DIR:Thermic64Recomp>"
        COMMENT "Copying SDL2, dxcompiler and dxil next to the executable")
endif()

if(PW64_WITH_FRONTEND)
    target_compile_definitions(Thermic64Recomp PRIVATE PW64_WITH_FRONTEND=1)
    target_link_libraries(Thermic64Recomp PRIVATE recompui recompinput)
    target_include_directories(Thermic64Recomp PRIVATE
        "${PW64_LIB_DIR}/RecompFrontend/recompui/include"
        "${PW64_LIB_DIR}/RecompFrontend/recompinput/include")

    set(PW64_RMLUI_ASSETS "${PW64_LIB_DIR}/RecompFrontend/recompui/lib/RmlUi/Samples/assets")
    add_custom_target(pw64_assets ALL
        COMMAND ${CMAKE_COMMAND} -E make_directory "${PW64_ASSET_DIR}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${PW64_ROOT_DIR}/assets/recomp.rcss"
                "${PW64_RMLUI_ASSETS}/LatoLatin-Regular.ttf"
                "${PW64_RMLUI_ASSETS}/LatoLatin-Bold.ttf"
                "${PW64_RMLUI_ASSETS}/LatoLatin-Italic.ttf"
                "${PW64_RMLUI_ASSETS}/NotoEmoji-Regular.ttf"
                "${PW64_ASSET_DIR}"
        COMMAND ${CMAKE_COMMAND} -E copy_directory
                "${PW64_ROOT_DIR}/assets/icons"
                "${PW64_ASSET_DIR}/icons"
        COMMAND ${CMAKE_COMMAND} -E make_directory
                "${PW64_ASSET_DIR}/promptfont"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${PW64_ROOT_DIR}/assets/promptfont/promptfont.ttf"
                "${PW64_ROOT_DIR}/assets/promptfont/LICENSE.txt"
                "${PW64_ASSET_DIR}/promptfont"
        COMMENT "Staging frontend assets for EU build")
    add_dependencies(Thermic64Recomp pw64_assets)
endif()

if(PW64_WITH_RECOMPILED)
    if(PW64_WITH_RUNTIME AND UNIX AND NOT APPLE)
        target_link_libraries(Thermic64Recomp PRIVATE
            -Wl,--start-group pw64_recompiled librecomp -Wl,--end-group)
    else()
        target_link_libraries(Thermic64Recomp PRIVATE pw64_recompiled)
    endif()
    target_compile_definitions(Thermic64Recomp PRIVATE PW64_WITH_RECOMPILED=1)
endif()

message(STATUS "Thermic64Recomp (EU) configuration:")
message(STATUS "  compiler          ${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}")
message(STATUS "  patches           ${PW64_WITH_PATCHES}")
