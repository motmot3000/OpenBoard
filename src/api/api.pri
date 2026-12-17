
HEADERS      += src/api/core/UBAPIHostProfile.h \
                src/api/core/UBAPIObjectObserver.h \
                src/api/core/UBAPIRequestDispatcher.h \
                src/api/core/UBAPIValue.h \
                src/api/core/UBAPIWidgetHost.h \
                src/api/core/UBAPIWorkScope.h \
                src/api/openboard/UBOpenBoardAPI.h \
                src/api/widget/UBW3CWidgetAPI.h \
                src/api/widget/UBWidgetMessageAPI.h \
                src/api/widget/UBWidgetUniboardAPI.h

SOURCES      += src/api/core/UBAPIObjectObserver.cpp \
                src/api/core/UBAPIRequestDispatcher.cpp \
                src/api/core/UBAPIWorkScope.cpp \
                src/api/openboard/UBOpenBoardAPI.cpp \
                src/api/openboard/UBOpenBoardActionAPI.cpp \
                src/api/openboard/UBOpenBoardDocumentActions.cpp \
                src/api/openboard/UBOpenBoardIntegrationActions.cpp \
                src/api/openboard/UBOpenBoardLibraryActions.cpp \
                src/api/openboard/UBOpenBoardObjectAPI.cpp \
                src/api/openboard/UBOpenBoardObjectEditAPI.cpp \
                src/api/openboard/UBOpenBoardPageAPI.cpp \
                src/api/openboard/UBOpenBoardResourceAPI.cpp \
                src/api/openboard/UBOpenBoardStrokeAPI.cpp \
                src/api/openboard/UBOpenBoardUIAPI.cpp \
                src/api/openboard/UBOpenBoardWidgetAPI.cpp \
                src/api/widget/UBW3CWidgetAPI.cpp \
                src/api/widget/UBWidgetMessageAPI.cpp \
                src/api/widget/UBWidgetUniboardAPI.cpp

QT += webchannel

contains(CONFIG, api_test_host) {
    DEFINES += OPENBOARD_ENABLE_API_TEST_HOST
    HEADERS += src/api/testhost/UBAPITestHost.h
    SOURCES += src/api/testhost/UBAPITestHost.cpp src/api/testhost/UBAPIItemChecks.cpp src/api/testhost/UBAPIContentChecks.cpp src/api/testhost/UBAPIIntegrationChecks.cpp
    RESOURCES += resources/api/test-host.qrc
}
