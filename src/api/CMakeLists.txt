# Core infrastructure (dispatcher, value, work scope, observer).
target_sources(${PROJECT_NAME} PRIVATE
    core/UBAPIObjectObserver.cpp
    core/UBAPIObjectObserver.h
    core/UBAPIRequestDispatcher.cpp
    core/UBAPIRequestDispatcher.h
    core/UBAPIValue.h
    core/UBAPIWorkScope.cpp
    core/UBAPIWorkScope.h
)

# OpenBoard facade (documents, pages, objects, UI, actions).
target_sources(${PROJECT_NAME} PRIVATE
    openboard/UBOpenBoardAPI.cpp
    openboard/UBOpenBoardAPI.h
    openboard/UBOpenBoardActionAPI.cpp
    openboard/UBOpenBoardDocumentActions.cpp
    openboard/UBOpenBoardIntegrationActions.cpp
    openboard/UBOpenBoardLibraryActions.cpp
    openboard/UBOpenBoardObjectAPI.cpp
    openboard/UBOpenBoardObjectEditAPI.cpp
    openboard/UBOpenBoardPageAPI.cpp
    openboard/UBOpenBoardResourceAPI.cpp
    openboard/UBOpenBoardStrokeAPI.cpp
    openboard/UBOpenBoardUIAPI.cpp
)

# Guidance bridge (TourGuide.js integration).
target_sources(${PROJECT_NAME} PRIVATE
    tutorial/UBTutorialAPI.cpp
    tutorial/UBTutorialAPI.h
)

# Legacy W3C widget bridges.
target_sources(${PROJECT_NAME} PRIVATE
    widget/UBW3CWidgetAPI.cpp
    widget/UBW3CWidgetAPI.h
    widget/UBWidgetMessageAPI.cpp
    widget/UBWidgetMessageAPI.h
    widget/UBWidgetUniboardAPI.cpp
    widget/UBWidgetUniboardAPI.h
)

# Development-only API test host and self checks.
if(OPENBOARD_ENABLE_API_TEST_HOST)
    target_sources(${PROJECT_NAME} PRIVATE
        testhost/UBAPITestHost.cpp
        testhost/UBAPITestHost.h
        testhost/UBAPIItemChecks.cpp
        testhost/UBAPIContentChecks.cpp
        testhost/UBAPIIntegrationChecks.cpp
    )
endif()
