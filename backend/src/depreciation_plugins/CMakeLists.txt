# Accelerated-depreciation DI plugins (`lib/sensen/depreciation/*.so`, globbed).
#
# FEATURE DISCOVERY AT BUILD TIME TOO: every directory here that has a `CMakeLists.txt` is one rule
# plugin, picked up by a glob, so adding a jurisdiction or a successor rule set edits ZERO existing
# build files. Each plugin calls:
#     ofc_add_depreciation_plugin(<name> SOURCES <files...> [LIBS <lib>...] MANIFEST manifest.json)
#
# The same arrangement `src/logic_plugins/CMakeLists.txt` uses in sensen, for the same reason.
#
# @author Olumuyiwa Oluwasanmi
include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/OfcDepreciationPlugin.cmake")

file(GLOB _ofc_dep_plugin_lists LIST_DIRECTORIES false CONFIGURE_DEPENDS
     "${CMAKE_CURRENT_SOURCE_DIR}/*/CMakeLists.txt")
list(SORT _ofc_dep_plugin_lists)
foreach(_ofc_dep_plugin_list IN LISTS _ofc_dep_plugin_lists)
    get_filename_component(_ofc_dep_plugin_dir "${_ofc_dep_plugin_list}" DIRECTORY)
    add_subdirectory("${_ofc_dep_plugin_dir}")
endforeach()
