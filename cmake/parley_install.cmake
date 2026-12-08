# Install rules and the CMake package config. Included
# when PARLEY_INSTALL is on.

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

if(CMAKE_VERSION VERSION_GREATER_EQUAL 3.23)
    # Headers install through the target's HEADERS
    # file set (see the top-level CMakeLists.txt).
    install(TARGETS parley EXPORT parleyTargets
        FILE_SET HEADERS DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
else()
    install(TARGETS parley EXPORT parleyTargets)
    install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
endif()
install(EXPORT parleyTargets
    FILE parleyTargets.cmake
    NAMESPACE parley::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/parley)

configure_package_config_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/cmake/parleyConfig.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/parleyConfig.cmake
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/parley)
write_basic_package_version_file(
    ${CMAKE_CURRENT_BINARY_DIR}/parleyConfigVersion.cmake
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion)
install(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/parleyConfig.cmake
    ${CMAKE_CURRENT_BINARY_DIR}/parleyConfigVersion.cmake
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/parley)

# Apache-2.0 section 4(d): recipients of the installed
# package must receive the attribution notices.
install(FILES
    ${CMAKE_CURRENT_SOURCE_DIR}/LICENSE
    ${CMAKE_CURRENT_SOURCE_DIR}/NOTICE
    DESTINATION ${CMAKE_INSTALL_DATADIR}/doc/parley)
