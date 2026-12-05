# Install rules and the CMake package config. Included
# when PARLEY_INSTALL is on.

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

install(TARGETS parley EXPORT parleyTargets)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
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
    COMPATIBILITY SameMinorVersion)
install(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/parleyConfig.cmake
    ${CMAKE_CURRENT_BINARY_DIR}/parleyConfigVersion.cmake
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/parley)
