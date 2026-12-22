cmake_minimum_required(VERSION 3.16)
project(nitro VERSION 0.1.0 LANGUAGES C)

include(GNUInstallDirs)
include(CheckCCompilerFlag)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE MinSizeRel CACHE STRING "Build type" FORCE)
endif()

set(NITRO_C_FLAGS -Wall -Wextra)
foreach(flag -Wno-unused-parameter -Wwrite-strings -Wno-string-plus-int)
    string(MAKE_C_IDENTIFIER "HAS_${flag}" flag_var)
    check_c_compiler_flag("${flag}" "${flag_var}")
    if(${flag_var})
        list(APPEND NITRO_C_FLAGS "${flag}")
    endif()
endforeach()

add_executable(nitro nitro.c)
target_compile_options(nitro PRIVATE ${NITRO_C_FLAGS})
install(TARGETS nitro RUNTIME DESTINATION "${CMAKE_INSTALL_SBINDIR}")

find_library(PAM_LIB pam REQUIRED)
add_library(pam_nitro MODULE pam_nitro.c)
set_target_properties(pam_nitro PROPERTIES PREFIX "")
target_compile_options(pam_nitro PRIVATE ${NITRO_C_FLAGS})
target_link_libraries(pam_nitro PRIVATE "${PAM_LIB}")
install(TARGETS pam_nitro LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}")

find_program(CARGO_EXECUTABLE cargo REQUIRED)

if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    set(CARGO_PROFILE "debug")
    set(CARGO_EXTRA_ARGS "")
else()
    set(CARGO_PROFILE "release")
    set(CARGO_EXTRA_ARGS "--release")
endif()

set(CARGO_TARGET_DIR "${CMAKE_CURRENT_BINARY_DIR}/cargo-target")
set(NITROCTL_OUT "${CMAKE_CURRENT_BINARY_DIR}/nitroctl")

add_custom_command(
    OUTPUT "${NITROCTL_OUT}"
    COMMAND "${CARGO_EXECUTABLE}" build
        --manifest-path "${CMAKE_CURRENT_SOURCE_DIR}/rs/Cargo.toml"
        --target-dir "${CARGO_TARGET_DIR}"
        ${CARGO_EXTRA_ARGS}
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "${CARGO_TARGET_DIR}/${CARGO_PROFILE}/nitroctl"
        "${NITROCTL_OUT}"
    DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/rs/Cargo.toml"
        "${CMAKE_CURRENT_SOURCE_DIR}/rs/Cargo.lock"
        "${CMAKE_CURRENT_SOURCE_DIR}/rs/src/main.rs"
    USES_TERMINAL
    COMMENT "Building nitroctl with cargo (${CARGO_PROFILE})"
)

add_custom_target(nitroctl-rs ALL DEPENDS "${NITROCTL_OUT}")
install(PROGRAMS "${NITROCTL_OUT}" DESTINATION "${CMAKE_INSTALL_BINDIR}")

install(FILES nitro.8 halt.8
    DESTINATION "${CMAKE_INSTALL_MANDIR}/man8"
)
install(FILES rs/man/nitroctl.1
    DESTINATION "${CMAKE_INSTALL_MANDIR}/man1"
)
install(FILES rs/completions/_nitroctl
    DESTINATION "${CMAKE_INSTALL_DATADIR}/zsh/site-functions"
)
