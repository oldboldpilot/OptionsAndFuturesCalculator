# DEPRECIATION RULE PLUGINS -- the one build description of an accelerated-depreciation DI plugin.
#
# A plugin is `ofc_add_depreciation_plugin(<name> SOURCES <files...> [LIBS <lib>...] [MANIFEST <file>])`.
# It is ONE MODULE library (target `ofc_dep_<name>`, file `<name>.so`) that implements
# `mortgage_calculator::depreciation::RuleSet` and exports the `extern "C"` handshake entries:
#   - `ofc_depreciation_rule_abi`
#   - `ofc_depreciation_rule_build_id`
#   - `ofc_depreciation_rule_register`
# It lands in `<build>/lib/sensen/depreciation/`, discovered at run time by its manifest.
#
# THE SHAPE IS `SensenLogicPlugin.cmake`'S ON PURPOSE. One plugin mechanism in this process means one
# set of ways to fail: the same install layout (`lib/sensen/<family>`), the same handshake trio, the
# same manifest-beside-library convention, the same hidden-visibility and $ORIGIN rules. A second
# convention would be a second thing to get right and a second thing to forget.
#
# THE BOUNDARY: a rule plugin links `depreciation_rule_port` and leaf libraries only -- NEVER
# `calculator_engine`, `proto_lib` or `sensen_slim`. The point of the seam is that a tax-rule edit
# cannot cascade into the engine, and linking the engine from the plugin would quietly restore the
# dependency the plugin exists to remove.
#
# @author Olumuyiwa Oluwasanmi

set(OFC_DEPRECIATION_PLUGIN_FORBIDDEN_LIBS
    calculator_engine proto_lib sensen_slim sensen sensen_objects sensen_static)

function(ofc_depreciation_plugin_check_libs name)
    foreach(_lib IN LISTS ARGN)
        if(_lib IN_LIST OFC_DEPRECIATION_PLUGIN_FORBIDDEN_LIBS)
            message(FATAL_ERROR
                "ofc_add_depreciation_plugin(${name}): LIBS names '${_lib}', a core target. A rule "
                "plugin links depreciation_rule_port and leaf libraries only, so a tax-rule edit "
                "never cascades into the engine.")
        endif()
    endforeach()
endfunction()

function(ofc_add_depreciation_plugin name)
    cmake_parse_arguments(PARSE_ARGV 1 _p "NO_INSTALL" "MANIFEST" "SOURCES;LIBS")
    if(NOT _p_SOURCES)
        message(FATAL_ERROR "ofc_add_depreciation_plugin(${name}): SOURCES is required")
    endif()
    foreach(_extra IN LISTS _p_UNPARSED_ARGUMENTS)
        if(NOT _extra STREQUAL "")
            message(FATAL_ERROR "ofc_add_depreciation_plugin(${name}): unknown argument '${_extra}'")
        endif()
    endforeach()
    ofc_depreciation_plugin_check_libs(${name} ${_p_LIBS})

    set(_dir "${CMAKE_BINARY_DIR}/lib/sensen/depreciation")
    if(WIN32)
        set(_suffix ".dll")
    else()
        set(_suffix ".so")
    endif()
    set(_target "ofc_dep_${name}")
    add_library(${_target} MODULE ${_p_SOURCES})
    target_link_libraries(${_target} PRIVATE depreciation_rule_port std_module ${_p_LIBS})
    set_target_properties(${_target} PROPERTIES
        PREFIX ""
        OUTPUT_NAME "${name}"
        SUFFIX "${_suffix}"
        CXX_STANDARD 23
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
        POSITION_INDEPENDENT_CODE ON
        # HIDDEN BY DEFAULT so the only symbols the loader can see are the three
        # the handshake names; a plugin that exported its internals would let a
        # later one bind to them by accident.
        CXX_VISIBILITY_PRESET hidden
        VISIBILITY_INLINES_HIDDEN ON
        LIBRARY_OUTPUT_DIRECTORY "${_dir}"
        RUNTIME_OUTPUT_DIRECTORY "${_dir}")
    # BOTH RPATHS POINT AT `lib/`, two directories up, because that is where
    # `depreciation_rule_port` lives in the build tree AND in the install tree --
    # a plugin at lib/sensen/depreciation finds it at lib/. The install variant
    # said `$ORIGIN/..`, which resolves to lib/sensen and holds nothing; nothing
    # exercises an install of these today, so it was wrong by construction rather
    # than wrong in use.
    if(UNIX AND NOT APPLE)
        set_property(TARGET ${_target} APPEND PROPERTY BUILD_RPATH "$ORIGIN/../..")
        set_property(TARGET ${_target} APPEND PROPERTY INSTALL_RPATH "$ORIGIN/../..")
    elseif(APPLE)
        set_property(TARGET ${_target} APPEND PROPERTY BUILD_RPATH "@loader_path/../..")
        set_property(TARGET ${_target} APPEND PROPERTY INSTALL_RPATH "@loader_path/../..")
    endif()
    add_dependencies(${_target} std_module depreciation_rule_port)

    if(_p_MANIFEST)
        get_filename_component(_manifest_abs "${_p_MANIFEST}" ABSOLUTE BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
        # THE MANIFEST IS COPIED BESIDE THE LIBRARY, and it is DATA rather than a
        # build artefact: it carries the sourced year table the rules read, so a
        # new tax year is a manifest edit and a re-copy, not a recompile.
        configure_file("${_manifest_abs}" "${_dir}/${name}.manifest.json" COPYONLY)
        if(NOT _p_NO_INSTALL)
            install(FILES "${_manifest_abs}" DESTINATION lib/sensen/depreciation
                    RENAME "${name}.manifest.json")
        endif()
    else()
        message(FATAL_ERROR
            "ofc_add_depreciation_plugin(${name}): MANIFEST is required. Feature discovery reads it, "
            "and the loader cross-checks its `features` against what the rule set registers in code.")
    endif()

    if(NOT _p_NO_INSTALL)
        install(TARGETS ${_target} LIBRARY DESTINATION lib/sensen/depreciation
                RUNTIME DESTINATION lib/sensen/depreciation)
    endif()
    set_property(GLOBAL APPEND PROPERTY OFC_DEPRECIATION_PLUGIN_TARGETS ${_target})
endfunction()
