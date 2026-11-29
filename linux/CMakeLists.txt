cmake_minimum_required(VERSION 3.22)
project(DbCowboy VERSION 0.1.0 LANGUAGES C CXX)

# A plain `cmake -S linux -B build` should produce the optimized build people ship.
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

include(FetchContent)
if(POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
endif()
set(CASS_BUILD_STATIC ON CACHE BOOL "Build the static CQL driver")
set(CASS_BUILD_SHARED OFF CACHE BOOL "Build the shared CQL driver")
FetchContent_Declare(cql_driver
    URL https://codeload.github.com/apache/cassandra-cpp-driver/tar.gz/refs/tags/2.17.1
    URL_HASH SHA256=e6ab5f5c60a916dd6c0dd9a19a883a4a1ab3d6b4e95cab925a186fecff08344e)
FetchContent_GetProperties(cql_driver)
if(NOT cql_driver_POPULATED)
    FetchContent_Populate(cql_driver)
    add_subdirectory("${cql_driver_SOURCE_DIR}" "${cql_driver_BINARY_DIR}" EXCLUDE_FROM_ALL)
endif()

find_package(PkgConfig REQUIRED)
find_package(PostgreSQL REQUIRED)
find_package(SQLite3 REQUIRED)
pkg_check_modules(GTK4 REQUIRED IMPORTED_TARGET gtk4>=4.12)
pkg_check_modules(PIXBUF REQUIRED IMPORTED_TARGET gdk-pixbuf-2.0)
pkg_check_modules(ADWAITA REQUIRED IMPORTED_TARGET libadwaita-1)
pkg_check_modules(FONTCONFIG REQUIRED IMPORTED_TARGET fontconfig pangoft2)
pkg_check_modules(SECRET REQUIRED IMPORTED_TARGET libsecret-1)
pkg_check_modules(JSONGLIB REQUIRED IMPORTED_TARGET json-glib-1.0)
pkg_check_modules(MONGO REQUIRED IMPORTED_TARGET libmongoc-1.0)
pkg_check_modules(REDIS REQUIRED IMPORTED_TARGET hiredis>=1.2)
pkg_check_modules(MYSQL REQUIRED IMPORTED_TARGET mysqlclient>=8.0)
pkg_check_modules(CURL REQUIRED IMPORTED_TARGET libcurl>=7.85)
find_package(Threads REQUIRED)
include(GNUInstallDirs)

set(extension_guide "${CMAKE_CURRENT_SOURCE_DIR}/../data/postgresql-extensions.json")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${extension_guide}")
file(READ "${extension_guide}" EXTENSION_GUIDE_JSON)
configure_file(extension_guide_data.hpp.in extension_guide_data.hpp @ONLY)
find_program(GLIB_COMPILE_RESOURCES glib-compile-resources REQUIRED)
set(rowdy_manifest "${CMAKE_CURRENT_SOURCE_DIR}/rowdy.gresource.xml")
set(rowdy_assets "${CMAKE_CURRENT_SOURCE_DIR}/../mascots")
set(rowdy_resource "${CMAKE_CURRENT_BINARY_DIR}/rowdy-resources.c")
file(GLOB rowdy_sources CONFIGURE_DEPENDS "${rowdy_assets}/*.png")
list(APPEND rowdy_sources "${CMAKE_CURRENT_SOURCE_DIR}/../designs/rowdy-review.png")
# Manrope (SIL Open Font License 1.1) is shared with the Windows edition; the app registers it at startup.
set(font_assets "${CMAKE_CURRENT_SOURCE_DIR}/../windows/src/DbCowboy/Assets")
list(APPEND rowdy_sources "${font_assets}/Manrope.ttf" "${font_assets}/LICENSE-Manrope.txt")
add_custom_command(OUTPUT "${rowdy_resource}"
    COMMAND "${GLIB_COMPILE_RESOURCES}" "${rowdy_manifest}" --sourcedir "${rowdy_assets}"
        --sourcedir "${CMAKE_CURRENT_SOURCE_DIR}/../designs" --sourcedir "${font_assets}"
        --generate-source --target "${rowdy_resource}"
    DEPENDS "${rowdy_manifest}" ${rowdy_sources}
    VERBATIM)
add_executable(dbcowboy main.cpp "${rowdy_resource}")
target_compile_features(dbcowboy PRIVATE cxx_std_20)
# Standard distribution hardening: it handles credentials and talks to remote servers.
target_compile_options(dbcowboy PRIVATE -fstack-protector-strong)
target_link_options(dbcowboy PRIVATE -Wl,-z,relro,-z,now)
target_include_directories(dbcowboy PRIVATE "${cql_driver_SOURCE_DIR}/include" "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(dbcowboy PRIVATE PkgConfig::GTK4 PkgConfig::ADWAITA PkgConfig::FONTCONFIG PkgConfig::SECRET PkgConfig::JSONGLIB
    PkgConfig::MONGO PkgConfig::REDIS PkgConfig::MYSQL PkgConfig::CURL PostgreSQL::PostgreSQL SQLite::SQLite3 Threads::Threads cassandra_static)
install(TARGETS dbcowboy)
install(FILES com.dbcowboy.App.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)

add_executable(dbcowboy-package-icon EXCLUDE_FROM_ALL package_icon.c)
target_link_libraries(dbcowboy-package-icon PRIVATE PkgConfig::PIXBUF)
set(rowdy_icon "${CMAKE_CURRENT_SOURCE_DIR}/../designs/rowdy-review.png")
foreach(size IN ITEMS 48 128 256 512)
    set(launcher_icon "${CMAKE_CURRENT_BINARY_DIR}/launcher-icons/${size}.png")
    add_custom_command(OUTPUT "${launcher_icon}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/launcher-icons"
        COMMAND dbcowboy-package-icon "${rowdy_icon}" ${size} "${launcher_icon}"
        DEPENDS dbcowboy-package-icon "${rowdy_icon}"
        VERBATIM)
    list(APPEND launcher_icons "${launcher_icon}")
    install(FILES "${launcher_icon}" DESTINATION "${CMAKE_INSTALL_DATADIR}/icons/hicolor/${size}x${size}/apps"
        RENAME com.dbcowboy.App.png)
endforeach()
add_custom_target(dbcowboy-launcher-icons DEPENDS ${launcher_icons})
add_dependencies(dbcowboy dbcowboy-launcher-icons)

install(FILES ../LICENSE DESTINATION ${CMAKE_INSTALL_DATADIR}/doc/dbcowboy RENAME copyright)
install(FILES "${font_assets}/LICENSE-Manrope.txt" DESTINATION ${CMAKE_INSTALL_DATADIR}/doc/dbcowboy/manrope)
install(FILES "${cql_driver_SOURCE_DIR}/LICENSE.txt"
    DESTINATION ${CMAKE_INSTALL_DATADIR}/doc/dbcowboy/cql-driver)

set(CPACK_GENERATOR DEB)
set(CPACK_PACKAGE_NAME dbcowboy)
if(NOT DEFINED CPACK_PACKAGE_VERSION)
    set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
endif()
string(TIMESTAMP package_date "%Y-%m-%d" UTC)
configure_file(com.dbcowboy.App.metainfo.xml.in com.dbcowboy.App.metainfo.xml @ONLY)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/com.dbcowboy.App.metainfo.xml"
    DESTINATION ${CMAKE_INSTALL_DATADIR}/metainfo)
set(CPACK_PACKAGE_CONTACT "DB Cowboy")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Native GTK workspace for PostgreSQL, MongoDB, Redis, SQLite, MySQL, MariaDB, ArangoDB, Cassandra and ScyllaDB")
set(CPACK_DEBIAN_PACKAGE_DEPENDS "libgtk-4-1, libadwaita-1-0, libpq5, libsecret-1-0, libjson-glib-1.0-0, libmongoc-1.0-0, libbson-1.0-0, libhiredis1.1.0, libsqlite3-0, libmysqlclient21, libcurl4t64, libuv1t64, libssl3t64, ca-certificates, glib-networking, openssh-client")
set(CPACK_PACKAGE_FILE_NAME "DbCowboy-linux-amd64")
include(CPack)

