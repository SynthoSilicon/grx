# Sources are listed explicitly (no globbing).
le_add_extension(grx
    # The core: no Tcl dependency. include/grx/ is the public C++ API
    # (#include "grx/route.hpp").
    CORE_SOURCES
        src/capacity.cpp
        src/extension.cpp
        src/layers.cpp
        src/limits.cpp
        src/map.cpp
        src/placed_pins.cpp
        src/route.cpp
        src/router.cpp
        src/steiner.cpp
    CORE_INCLUDE  include
    LINK          le::tbb
    TESTS
        tests/unit/capacity_test.cpp
        tests/unit/layers_test.cpp
        tests/unit/map_test.cpp
        tests/unit/placed_pins_test.cpp
        tests/unit/route_test.cpp
        tests/unit/router_test.cpp
        tests/unit/steiner_test.cpp
    # Tcl commands: SWIG declarations, and their C++ (linked into le_tcl only).
    TCL_SWIG      tcl/grx.i
    TCL_SOURCES   tcl/grx_tcl.cpp
    # The Congestion window and its toolbar button (linked into le_shell only).
    GUI_SOURCES   gui/grx_gui.cpp
    GUI_ICONS     gui/icons.svg
)

# Warning-free under -Wall -Wextra. Layout Engine's headers are included as
# system headers, so their warnings don't drown ours.
get_target_property(grx_le_includes le::extension_sdk INTERFACE_INCLUDE_DIRECTORIES)
foreach(target grx_core grx_tests grx_tcl grx_gui)
    if(TARGET ${target})
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wno-missing-field-initializers)
        if(grx_le_includes)
            target_include_directories(${target} SYSTEM PRIVATE ${grx_le_includes})
        endif()
    endif()
endforeach()
