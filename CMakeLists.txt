project(codal-jacdac)

include("${CODAL_UTILS_LOCATION}")

list(APPEND INCLUDE_DIRS
    "${CMAKE_CURRENT_SOURCE_DIR}/inc"
    "${CMAKE_CURRENT_SOURCE_DIR}/jacdac"
)

file(GLOB SOURCE_FILES "${CMAKE_CURRENT_SOURCE_DIR}/jacdac/*.c"
                       "${CMAKE_CURRENT_SOURCE_DIR}/source/*.cpp")

# The Jacdac timings are in microseconds: these files are optimised even when the target is
# built with -O0 (the last -O on the command line wins).
set_source_files_properties(${SOURCE_FILES} PROPERTIES COMPILE_FLAGS "-O2")

include_directories(${INCLUDE_DIRS})

add_library(codal-jacdac ${SOURCE_FILES})

target_link_libraries(codal-jacdac codal-core)

# expose it to parent cmake.
target_include_directories(codal-jacdac PUBLIC ${INCLUDE_DIRS})
