# Turns the pack builder's record of what it read into a depfile for Ninja.
# cmake -DRECORD=<build_record.txt> -DOUTPUT=<first output> -DDEPFILE=<file> -P pack_depfile.cmake
if(NOT EXISTS "${RECORD}")
    message(FATAL_ERROR "no ${RECORD}: build_packs.c must end with nt_builder_write_record(<pack dir>)")
endif()
file(STRINGS "${RECORD}" inputs REGEX "^input " ENCODING UTF-8)
set(text "${OUTPUT}:")
foreach(line IN LISTS inputs)
    # "input <mtime> <size> <path>"; -1 -1 marks a missing file, which Ninja would rebuild for forever.
    if(line MATCHES "^input [0-9]+ [0-9]+ (.+)$")
        string(REPLACE " " "\\ " path "${CMAKE_MATCH_1}")
        string(APPEND text " \\\n  ${path}")
    endif()
endforeach()
file(WRITE "${DEPFILE}" "${text}\n")
