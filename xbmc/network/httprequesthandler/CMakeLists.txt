if(TARGET ${APP_NAME_LC}::MicroHttpd)
  set(SOURCES HTTPFileHandler.cpp
              HTTPImageHandler.cpp
              HTTPImageTransformationHandler.cpp
              HTTPJsonRpcHandler.cpp
              HTTPStudioHandler.cpp
              HTTPRequestHandlerUtils.cpp
              HTTPVfsHandler.cpp
              HTTPWebinterfaceAddonsHandler.cpp
              HTTPWebinterfaceHandler.cpp
              IHTTPRequestHandler.cpp)

  if(TARGET ${APP_NAME_LC}::Python)
    list(APPEND SOURCES HTTPPythonHandler.cpp)
  endif()

  set(HEADERS HTTPFileHandler.h
              HTTPImageHandler.h
              HTTPImageTransformationHandler.h
              HTTPJsonRpcHandler.h
              HTTPStudioHandler.h
              CB1StudioProtocol.h
              HTTPRequestHandlerUtils.h
              HTTPVfsHandler.h
              HTTPWebinterfaceAddonsHandler.h
              HTTPWebinterfaceHandler.h
              IHTTPRequestHandler.h)
  if(TARGET ${APP_NAME_LC}::Python)
    list(APPEND HEADERS HTTPPythonHandler.h)
  endif()

  if(ENABLE_DVBRIDGE)
    list(APPEND SOURCES CB1StudioLogs.cpp CB1StudioSystem.cpp CB1StudioRemote.cpp)
    list(APPEND HEADERS CB1StudioLogs.h CB1StudioSystem.h CB1StudioRemote.h)
  endif()

  core_add_library(network_httprequesthandlers)
endif()
