# dwarfforker: Dwarf Fortress saves in a forked process (Linux) -- external DFHack plugin.
project(dwarfforker)

dfhack_plugin(dwarfforker src/dwarfforker.cpp)
target_compile_features(dwarfforker PRIVATE cxx_std_20)
# without this, glibc may refuse to unload the plugin and `unload`/`load` keeps the old code
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    target_compile_options(dwarfforker PRIVATE -fno-gnu-unique)
endif()
# the version `dwarfforker status` shows: the git tag (e.g. v0.1.0 -> 0.1.0), else "dev"
execute_process(COMMAND git -C "${CMAKE_CURRENT_SOURCE_DIR}" describe --tags --always --dirty
                OUTPUT_VARIABLE DWARFFORKER_VERSION OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
string(REGEX REPLACE "^v" "" DWARFFORKER_VERSION "${DWARFFORKER_VERSION}")
if(NOT DWARFFORKER_VERSION)
    set(DWARFFORKER_VERSION dev)
endif()
target_compile_definitions(dwarfforker PRIVATE PLUGIN_VERSION="${DWARFFORKER_VERSION}")
