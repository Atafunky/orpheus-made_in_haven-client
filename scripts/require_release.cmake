if(NOT config STREQUAL "Release")
    message(FATAL_ERROR "Build package_release using the Release configuration")
endif()
