# Writes OUTPUT: the file INPUT as a byte array named NAME, so it is built into the
# launcher. Run by the build (cmake -P), with no tools beyond CMake.

file(READ "${INPUT}" hex HEX)
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," bytes "${hex}")
string(REGEX REPLACE "((0x[0-9a-f][0-9a-f],){24})" "\\1\n" bytes "${bytes}")
get_filename_component(source "${INPUT}" NAME)
set(content "// Made by cmake/EmbedFile.cmake from ${source}; don't edit.\n\nconstexpr unsigned char ${NAME}[] = {\n${bytes}};\n")
# Only rewrite it when it changed, so a configure alone doesn't rebuild.
if(EXISTS "${OUTPUT}")
    file(READ "${OUTPUT}" old)
    if(old STREQUAL content)
        return()
    endif()
endif()
file(WRITE "${OUTPUT}" "${content}")
