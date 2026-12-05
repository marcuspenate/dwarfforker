# dwarfforker: Dwarf Fortress saves in a forked process (Linux) -- external DFHack plugin.
project(dwarfforker)

dfhack_plugin(dwarfforker src/dwarfforker.cpp)
target_compile_features(dwarfforker PRIVATE cxx_std_20)
# without this, glibc may refuse to unload the plugin and `unload`/`load` keeps the old code
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    target_compile_options(dwarfforker PRIVATE -fno-gnu-unique)
endif()
