# Keep the upstream macOS artwork on each product that owns its icon.
# Pro Tools supplies the icon for AAX bundles.
function(t3k_bundle_icons product artwork)
    foreach(format IN ITEMS Standalone AU VST3 CLAP AUv3 AUv3Host)
        set(target "${product}_${format}")
        if(NOT TARGET "${target}")
            continue()
        endif()
        pulp_app_icon("${target}" SOURCE "${artwork}")
        if(format STREQUAL "AUv3" OR format STREQUAL "AUv3Host")
            # The optional macOS extension and container templates in Pulp
            # 1.321.0 omit MACOSX_BUNDLE_ICON_FILE. Bind it before signing
            # in local copies of the configured plists.
            get_target_property(plist "${target}" MACOSX_BUNDLE_INFO_PLIST)
            get_target_property(icon "${target}" MACOSX_BUNDLE_ICON_FILE)
            set(output "${CMAKE_CURRENT_BINARY_DIR}/${target}-Icon-Info.plist")
            execute_process(COMMAND /usr/bin/plutil -replace CFBundleIconFile
                -string "${icon}" -o "${output}" "${plist}" COMMAND_ERROR_IS_FATAL ANY)
            set_property(TARGET "${target}" PROPERTY MACOSX_BUNDLE_INFO_PLIST "${output}")
        endif()
    endforeach()
endfunction()
