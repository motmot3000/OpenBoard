find_package(Qt${QT_VERSION} REQUIRED COMPONENTS Test Qml)

add_executable(ub-api-dispatcher-test
    api/UBAPIRequestDispatcherTest.cpp
    ../src/api/core/UBAPIHostProfile.h
    ../src/api/core/UBAPIRequestDispatcher.cpp
    ../src/api/core/UBAPIRequestDispatcher.h
)
target_include_directories(ub-api-dispatcher-test PRIVATE ../src)
target_link_libraries(ub-api-dispatcher-test PRIVATE Qt${QT_VERSION}::Test)
add_test(NAME api-request-dispatcher COMMAND ub-api-dispatcher-test)

add_executable(ub-application-profile-test
    api/UBApplicationProfileTest.cpp
    ../src/core/UBApplicationProfile.cpp
    ../src/core/UBApplicationProfile.h
)
target_include_directories(ub-application-profile-test PRIVATE ../src)
target_link_libraries(ub-application-profile-test PRIVATE Qt${QT_VERSION}::Test)
add_test(NAME application-profile COMMAND ub-application-profile-test)

if(Qt5_VERSION AND Qt5_VERSION VERSION_LESS "5.15")
    qt5_add_resources(API_JAVASCRIPT_RESOURCES api/javascript-test.qrc)
else()
    qt_add_resources(API_JAVASCRIPT_RESOURCES api/javascript-test.qrc)
endif()
add_executable(ub-api-javascript-test api/UBAPIJavaScriptTest.cpp ${API_JAVASCRIPT_RESOURCES})
target_link_libraries(ub-api-javascript-test PRIVATE Qt${QT_VERSION}::Test Qt${QT_VERSION}::Qml)
add_test(NAME api-javascript-facade COMMAND ub-api-javascript-test)

add_executable(ub-document-toc-test
    api/UBDocumentTocTest.cpp
    ../src/document/UBDocumentToc.cpp
    ../src/document/UBTocSerializer.cpp
)
target_include_directories(ub-document-toc-test PRIVATE ../src)
target_link_libraries(ub-document-toc-test PRIVATE Qt${QT_VERSION}::Test)
add_test(NAME document-toc COMMAND ub-document-toc-test)

add_executable(ub-document-page-copy-test
    api/UBDocumentPageCopyTest.cpp
    ../src/document/UBDocumentPageCopy.cpp
)
target_include_directories(ub-document-page-copy-test PRIVATE ../src)
target_link_libraries(ub-document-page-copy-test PRIVATE Qt${QT_VERSION}::Test)
add_test(NAME document-page-copy COMMAND ub-document-page-copy-test)

add_executable(ub-document-page-removal-test
    api/UBDocumentPageRemovalTest.cpp
    ../src/document/UBDocumentPageRemoval.cpp
)
target_include_directories(ub-document-page-removal-test PRIVATE ../src)
target_link_libraries(ub-document-page-removal-test PRIVATE Qt${QT_VERSION}::Test)
add_test(NAME document-page-removal COMMAND ub-document-page-removal-test)

if(OPENBOARD_ENABLE_API_TEST_HOST)
    add_test(NAME api-test-smoke
        COMMAND ${CMAKE_COMMAND}
            -DOPENBOARD_BINARY=$<TARGET_FILE:${PROJECT_NAME}>
            -DOPENBOARD_BUILD_DIR=${CMAKE_BINARY_DIR}
            -P ${CMAKE_CURRENT_SOURCE_DIR}/run-api-smoke.cmake)
    set_tests_properties(api-test-smoke PROPERTIES TIMEOUT 180)
endif()
