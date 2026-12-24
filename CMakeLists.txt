cmake_minimum_required(VERSION 3.14)

project(
    wintc-powertoys
    VERSION 0.5.0
    DESCRIPTION "PowerToys for xfce-winxp-tc"
    LANGUAGES C
)

include(GNUInstallDirs)
include(CTest)
find_package(PkgConfig REQUIRED)

pkg_check_modules(GTK3     REQUIRED IMPORTED_TARGET gtk+-3.0)
pkg_check_modules(GIO_UNIX REQUIRED IMPORTED_TARGET gio-unix-2.0)
pkg_check_modules(X11      REQUIRED IMPORTED_TARGET x11)
pkg_check_modules(XRANDR   REQUIRED IMPORTED_TARGET xrandr)
pkg_check_modules(COMGTK   REQUIRED IMPORTED_TARGET wintc-comgtk)
pkg_check_modules(EXEC     REQUIRED IMPORTED_TARGET wintc-exec)
pkg_check_modules(REGISTRY REQUIRED IMPORTED_TARGET wintc-registry)
pkg_check_modules(SHLANG   REQUIRED IMPORTED_TARGET wintc-shlang)
pkg_check_modules(SHELLDPA REQUIRED IMPORTED_TARGET wintc-shelldpa)
pkg_check_modules(SHELLEXT REQUIRED IMPORTED_TARGET wintc-shellext)

set(CMAKE_C_STANDARD 11)
add_compile_options(-Wall -Wextra -Werror)

set(BUNDLE_DIR ${CMAKE_INSTALL_LIBDIR}/wintc/powertoys)

# The API library
#
add_library(
    wintc-powertoys-lib SHARED
    lib/context.c
    lib/manager.c
)
set_target_properties(
    wintc-powertoys-lib PROPERTIES
    OUTPUT_NAME wintc-powertoys
    VERSION     ${PROJECT_VERSION}
    SOVERSION   ${PROJECT_VERSION_MAJOR}
)
target_compile_definitions(
    wintc-powertoys-lib
    PRIVATE WINTC_PT_BUNDLE_DIR="${CMAKE_INSTALL_FULL_LIBDIR}/wintc/powertoys"
)
target_link_libraries(
    wintc-powertoys-lib
    PUBLIC  PkgConfig::GTK3
    PRIVATE PkgConfig::SHELLDPA
)
install(
    TARGETS wintc-powertoys-lib
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
install(
    FILES lib/powertoys.h
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/wintc
)

# The taskbar host, installed as a wintc shell toolbar
#
add_library(wintc-toolbar-powertoys MODULE host/taskband.c)
target_link_libraries(
    wintc-toolbar-powertoys
    PRIVATE wintc-powertoys-lib PkgConfig::SHELLEXT ${CMAKE_DL_LIBS}
)
install(
    TARGETS wintc-toolbar-powertoys
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}/wintc/toolbar
)
install(
    FILES host/powertoys.desktop
    DESTINATION ${CMAKE_INSTALL_DATADIR}/wintc/toolbar
)

# The PowerToys window
#
add_executable(wintc-powertoys app/main.c)
target_link_libraries(wintc-powertoys PRIVATE wintc-powertoys-lib)

# Search used to be the Search toolbar, on the Service-Pack-1 branch of
# xfce-winxp-tc - it would run alongside the toy
#
set(CPACK_DEBIAN_PACKAGE_CONFLICTS libwintc-toolbar-search)
install(TARGETS wintc-powertoys RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(
    FILES app/wintc-powertoys.desktop app/wintc-mailalert.desktop
    DESTINATION ${CMAKE_INSTALL_DATADIR}/applications
)

# Toys - each is a directory with toy.so, toy.ini and any other files it uses
#
function(add_toy ID)
    cmake_parse_arguments(
        TOY "" "" "SOURCES;FILES;LIBRARIES;RESOURCES" ${ARGN}
    )

    set(TOY_DIR toys/${ID})
    list(TRANSFORM TOY_SOURCES PREPEND ${TOY_DIR}/)
    list(TRANSFORM TOY_FILES   PREPEND ${TOY_DIR}/)

    configure_file(
        ${TOY_DIR}/toy.ini.in
        ${CMAKE_CURRENT_BINARY_DIR}/${TOY_DIR}/toy.ini
        @ONLY
    )

    # GResources, built into the toy
    #
    if (TOY_RESOURCES)
        find_program(GLIB_COMPILE_RESOURCES glib-compile-resources REQUIRED)

        set(RES_DIR ${CMAKE_CURRENT_SOURCE_DIR}/${TOY_DIR}/res)
        set(RES_C   ${CMAKE_CURRENT_BINARY_DIR}/${TOY_DIR}/resources.c)

        list(TRANSFORM TOY_RESOURCES PREPEND ${RES_DIR}/)

        add_custom_command(
            OUTPUT  ${RES_C}
            COMMAND ${GLIB_COMPILE_RESOURCES}
                    --sourcedir=${RES_DIR} --generate-source
                    --target=${RES_C} ${RES_DIR}/resources.xml
            DEPENDS ${RES_DIR}/resources.xml ${TOY_RESOURCES}
        )

        list(APPEND TOY_SOURCES ${RES_C})
    endif()

    add_library(toy-${ID} MODULE ${TOY_SOURCES})
    set_target_properties(
        toy-${ID} PROPERTIES
        PREFIX                   ""
        OUTPUT_NAME              toy
        LIBRARY_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/${TOY_DIR}
    )
    target_link_libraries(
        toy-${ID}
        PRIVATE wintc-powertoys-lib ${TOY_LIBRARIES}
    )

    install(
        TARGETS toy-${ID}
        LIBRARY DESTINATION ${BUNDLE_DIR}/${ID}
    )
    install(
        FILES ${CMAKE_CURRENT_BINARY_DIR}/${TOY_DIR}/toy.ini ${TOY_FILES}
        DESTINATION ${BUNDLE_DIR}/${ID}
    )
endfunction()

add_toy(
    calendar
    SOURCES   calendar.c
    FILES     calendar.css
    LIBRARIES PkgConfig::SHELLDPA
)

add_toy(
    langbar
    SOURCES   langbar.c toy.c
    LIBRARIES PkgConfig::COMGTK PkgConfig::X11
)

add_toy(
    mailalert
    SOURCES   toy.c mailwatch.c goa.c
    LIBRARIES PkgConfig::GIO_UNIX
)

add_toy(
    search
    SOURCES   apps.c files.c srchbar.c toy.c
    RESOURCES appstyles.css srchbar.ui
    LIBRARIES PkgConfig::GIO_UNIX PkgConfig::COMGTK PkgConfig::EXEC
              PkgConfig::REGISTRY PkgConfig::SHELLDPA PkgConfig::SHLANG
)

add_toy(
    taskmgr
    SOURCES   toy.c
)

# The Task Manager window is its own program, installed with the toy
#
add_executable(
    wintc-pt-taskmgr
    toys/taskmgr/taskmgr.c
    toys/taskmgr/procs.c
    toys/taskmgr/nvml.c
)
target_link_libraries(
    wintc-pt-taskmgr
    PRIVATE PkgConfig::GTK3 PkgConfig::GIO_UNIX PkgConfig::X11 ${CMAKE_DL_LIBS}
)
set_target_properties(
    wintc-pt-taskmgr PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/toys/taskmgr
)
install(
    TARGETS wintc-pt-taskmgr
    RUNTIME DESTINATION ${BUNDLE_DIR}/taskmgr
)

add_toy(
    autodim
    SOURCES   ddc.c gamma.c sun.c toy.c
    FILES     autodim.css
    LIBRARIES PkgConfig::SHELLDPA PkgConfig::X11 PkgConfig::XRANDR m
)

# Tests
#
if (BUILD_TESTING)
    add_executable(
        test-autodim
        tests/test-autodim.c
        toys/autodim/ddc.c
        toys/autodim/sun.c
    )
    target_link_libraries(test-autodim PRIVATE PkgConfig::GIO_UNIX m)
    add_test(NAME autodim COMMAND test-autodim)

    add_executable(test-manager tests/test-manager.c)
    target_link_libraries(test-manager PRIVATE wintc-powertoys-lib)
    add_test(NAME manager COMMAND test-manager)

    add_executable(
        test-mailwatch
        tests/test-mailwatch.c
        toys/mailalert/mailwatch.c
    )
    add_executable(test-goa tests/test-goa.c toys/mailalert/goa.c)
    target_link_libraries(test-goa PRIVATE PkgConfig::GIO_UNIX)
    add_test(NAME goa COMMAND test-goa)
    target_compile_definitions(
        test-mailwatch PRIVATE
        "IDLE_SLICE=(G_USEC_PER_SEC / 2)" "OPEN_CHECK=(G_USEC_PER_SEC / 2)"
    )
    target_link_libraries(test-mailwatch PRIVATE PkgConfig::GIO_UNIX)
    add_test(NAME mailwatch COMMAND test-mailwatch)
endif()

# Debian package
#
set(CPACK_GENERATOR                 DEB)
set(CPACK_PACKAGING_INSTALL_PREFIX  /usr)
set(CPACK_PACKAGE_CONTACT           "Daerux08 <Daerux08@users.noreply.github.com>")
set(CPACK_DEBIAN_FILE_NAME          DEB-DEFAULT)
set(CPACK_DEBIAN_PACKAGE_SECTION    x11)
set(
    CPACK_DEBIAN_PACKAGE_DEPENDS
    "libc6, libgtk-3-0t64 | libgtk-3-0, libx11-6, libxrandr2, libwintc-comgtk, libwintc-exec, libwintc-registry, libwintc-shelldpa, libwintc-shellext, libwintc-shlang, wintc-taskband"
)
set(CPACK_DEBIAN_PACKAGE_RECOMMENDS "glib-networking, gnome-online-accounts-gtk, gnome-session-canberra")
set(
    CPACK_DEBIAN_PACKAGE_CONTROL_EXTRA
    ${CMAKE_CURRENT_SOURCE_DIR}/packaging/triggers
)
include(CPack)
