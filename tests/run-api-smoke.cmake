if(NOT OPENBOARD_BINARY OR NOT EXISTS "${OPENBOARD_BINARY}")
    message(FATAL_ERROR "The OpenBoard executable is unavailable.")
endif()

set(stage "${OPENBOARD_BUILD_DIR}/ctest-stage")
set(home "${OPENBOARD_BUILD_DIR}/ctest-home")
file(REMOVE_RECURSE "${stage}" "${home}")
file(MAKE_DIRECTORY "${stage}" "${home}/Documents" "${home}/tmp")

execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env
        "DESTDIR=${stage}"
        "${CMAKE_COMMAND}" --install "${OPENBOARD_BUILD_DIR}"
    RESULT_VARIABLE install_result
)
if(NOT install_result EQUAL 0)
    message(FATAL_ERROR "OpenBoard API smoke staging failed with ${install_result}.")
endif()

execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env
        "HOME=${home}"
        "TMPDIR=${home}/tmp"
        "OPENBOARD_BASE=${stage}"
        "QT_QPA_PLATFORM=offscreen"
        "QT_OPENGL=software"
        "QTWEBENGINE_CHROMIUM_FLAGS=--disable-gpu"
        "${OPENBOARD_BINARY}" --api-test-smoke
    RESULT_VARIABLE smoke_result
)
if(NOT smoke_result EQUAL 0)
    message(FATAL_ERROR "OpenBoard API smoke failed with ${smoke_result}.")
endif()
