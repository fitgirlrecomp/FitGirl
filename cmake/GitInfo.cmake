# Regenerates <build>/generated/harness/git_info.hpp on every build. The file is rewritten
# only when its content changes, so an unchanged commit does not trigger recompilation.

set(HARNESS_GENERATED_DIR "${CMAKE_BINARY_DIR}/generated")
set(HARNESS_GIT_INFO_HEADER "${HARNESS_GENERATED_DIR}/harness/git_info.hpp")

add_custom_target(harness_git_info
    COMMAND "${CMAKE_COMMAND}"
            "-DSOURCE_DIR=${CMAKE_SOURCE_DIR}"
            "-DOUTPUT=${HARNESS_GIT_INFO_HEADER}"
            -P "${CMAKE_SOURCE_DIR}/cmake/GitInfoScript.cmake"
    BYPRODUCTS "${HARNESS_GIT_INFO_HEADER}"
    COMMENT "Recording git commit of the harness"
    VERBATIM)
