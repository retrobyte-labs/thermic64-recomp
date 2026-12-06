# Isolated build hooks for eu-gfx-modern (Live Classic <-> Modern toggle +
# native RT64 HD texture pack registration).
#
# Designed to coexist cleanly with eu-splitscreen-poc:
#   - Touches zero upstream files, zero patches/TOMLs, and zero host-symbol IDs.
#   - Adapts gen_src/frontend.cpp in-place if another EU feature already staged
#     it, otherwise stages it from src/frontend.cpp.
#   - Uses anchors in callbacks.cpp and frontend.cpp that split-screen does not
#     modify.

if(PW64_WITH_RUNTIME AND PW64_WITH_RECOMPILED AND PW64_WITH_FRONTEND)
    set(_pw64_gfx_frontend_src "${PW64_GEN_SRC}/frontend.cpp")
    if("${_pw64_gfx_frontend_src}" IN_LIST PW64_SOURCES)
        set(_pw64_gfx_frontend_in "${_pw64_gfx_frontend_src}")
    else()
        set(_pw64_gfx_frontend_in "${PW64_ROOT_DIR}/src/frontend.cpp")
    endif()

    pw64_eu_adapt_file(
        "${_pw64_gfx_frontend_in}"
        "${_pw64_gfx_frontend_src}"
        "#include \"pw64/frontend.h\""
        "#include \"pw64/frontend.h\"\n#include \"pw64/gfx_modern.h\"")

    pw64_eu_adapt_file(
        "${_pw64_gfx_frontend_src}"
        "${_pw64_gfx_frontend_src}"
        "    recompui::config::create_mods_tab();"
        "    recompui::config::create_mods_tab();\n    pw64::gfx_modern::init();")

    pw64_eu_adapt_file(
        "${_pw64_gfx_frontend_src}"
        "${_pw64_gfx_frontend_src}"
        "    std::fprintf(stderr, \"[pw64] frontend ready: launcher, ROM picker and config menu\\n\");"
        "    pw64::gfx_modern::on_config_finalized();\n    std::fprintf(stderr, \"[pw64] frontend ready: launcher, ROM picker and config menu\\n\");")

    list(REMOVE_ITEM PW64_SOURCES "${PW64_ROOT_DIR}/src/frontend.cpp")
    if(NOT "${_pw64_gfx_frontend_src}" IN_LIST PW64_SOURCES)
        list(APPEND PW64_SOURCES "${_pw64_gfx_frontend_src}")
    endif()

    pw64_eu_adapt_file(
        "${PW64_GEN_SRC}/callbacks.cpp"
        "${PW64_GEN_SRC}/callbacks.cpp"
        "#if defined(__APPLE__)\n#   include <SDL_metal.h>\n#   include <pthread.h>\n#endif"
        "#if defined(__APPLE__)\n#   include <SDL_metal.h>\n#   include <pthread.h>\n#elif defined(__linux__)\n#   include <sys/syscall.h>\n#   include <unistd.h>\n#endif")

    pw64_eu_adapt_file(
        "${PW64_GEN_SRC}/callbacks.cpp"
        "${PW64_GEN_SRC}/callbacks.cpp"
        "    if (!pthread_main_np()) {\n        return;\n    }\n#endif"
        "    if (!pthread_main_np()) {\n        return;\n    }\n#elif defined(__linux__)\n    static thread_local const bool s_is_main_thread =\n        (::getpid() == static_cast<pid_t>(::syscall(SYS_gettid)));\n    if (!s_is_main_thread) {\n        return;\n    }\n#endif")

    pw64_eu_adapt_file(
        "${PW64_GEN_SRC}/callbacks.cpp"
        "${PW64_GEN_SRC}/callbacks.cpp"
        "#   include \"pw64/frontend.h\""
        "#   include \"pw64/frontend.h\"\n#   include \"pw64/gfx_modern.h\"")

    pw64_eu_adapt_file(
        "${PW64_GEN_SRC}/callbacks.cpp"
        "${PW64_GEN_SRC}/callbacks.cpp"
        "    refresh_primary_controller();"
        "    refresh_primary_controller();\n    pw64::gfx_modern::poll_hotkey();")

    list(APPEND PW64_SOURCES "${PW64_EU_DIR}/src/gfx_modern.cpp")
endif()
