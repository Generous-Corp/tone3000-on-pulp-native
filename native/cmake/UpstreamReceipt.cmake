# Use the same normalized path as configure_file when Ninja tracks both
# the upstream metadata and its bundle copy as configure dependencies.
get_filename_component(T3K_UPSTREAM_RECEIPT "../upstream-source.json" ABSOLUTE)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${T3K_UPSTREAM_RECEIPT}")
file(READ "${T3K_UPSTREAM_RECEIPT}" _upstream_receipt)
foreach(_field IN ITEMS repository commit version tag release_notes_url)
    string(JSON T3K_UPSTREAM_${_field} GET "${_upstream_receipt}" "${_field}")
endforeach()
