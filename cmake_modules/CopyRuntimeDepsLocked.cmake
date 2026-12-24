# Several targets copy the same DLLs into one directory, so parallel POST_BUILD steps have to take turns
file(LOCK "${LOCK_FILE}" TIMEOUT 300)

file(STRINGS "${RUNTIME_LIBS_FILE}" runtimeLibs)

execute_process(
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${runtimeLibs} "${DESTINATION}"
    COMMAND_ERROR_IS_FATAL ANY
)

file(LOCK "${LOCK_FILE}" RELEASE)
