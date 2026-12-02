# Runs EXE with ARGS (a list) and requires exit status RC and output matching EXPECT, so a
# refusal is pinned by both its code and its reason.
execute_process(COMMAND "${EXE}" ${ARGS} RESULT_VARIABLE status OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(NOT status EQUAL RC)
    message(FATAL_ERROR "${EXE} exited with ${status}, not ${RC}:\n${out}${err}")
endif()
if(NOT "${out}${err}" MATCHES "${EXPECT}")
    message(FATAL_ERROR "${EXE} did not print '${EXPECT}':\n${out}${err}")
endif()
