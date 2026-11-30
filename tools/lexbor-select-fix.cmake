# Lexbor 3.0.0 reads the selected-option count for list boxes as well as
# single-row selects. Collect it before the display-size-specific branch.
set(lexbor_select "${lexbor_SOURCE_DIR}/source/lexbor/html/interfaces/select_element.c")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${lexbor_select}")
file(READ "${lexbor_select}" lexbor_select_contents)
set(lexbor_select_old [=[
    if (display_size == 1) {
        snctx.first = NULL;
        snctx.last = NULL;
        snctx.selected = 0;

        status = lxb_html_select_list_of_options(el,
                                                 lxb_html_select_selectedness_one_cb,
                                                 &snctx);
        if (status != LXB_STATUS_OK) {
            return LXB_DOM_EXCEPTION_ERR;
        }

        if (snctx.selected == 0) {
]=])
set(lexbor_select_new [=[
    snctx.first = NULL;
    snctx.last = NULL;
    snctx.selected = 0;

    status = lxb_html_select_list_of_options(el,
                                             lxb_html_select_selectedness_one_cb,
                                             &snctx);
    if (status != LXB_STATUS_OK) {
        return LXB_DOM_EXCEPTION_ERR;
    }

    if (display_size == 1) {
        if (snctx.selected == 0) {
]=])
string(FIND "${lexbor_select_contents}" "${lexbor_select_old}" lexbor_select_match)
if(NOT lexbor_select_match EQUAL -1)
    string(REPLACE "${lexbor_select_old}" "${lexbor_select_new}"
        lexbor_select_contents "${lexbor_select_contents}")
    set(lexbor_patch_dir "${CMAKE_CURRENT_BINARY_DIR}/lexbor-patched")
    file(MAKE_DIRECTORY "${lexbor_patch_dir}")
    set(lexbor_select_fixed "${lexbor_patch_dir}/select_element.c")
    file(CONFIGURE OUTPUT "${lexbor_select_fixed}" CONTENT "${lexbor_select_contents}" @ONLY)
    set_property(SOURCE "${lexbor_select}" TARGET_DIRECTORY lexbor_static PROPERTY HEADER_FILE_ONLY TRUE)
    target_sources(lexbor_static PRIVATE "${lexbor_select_fixed}")
    message(STATUS "Lexbor select-element patch applied to the build-tree copy.")
else()
    string(FIND "${lexbor_select_contents}" "${lexbor_select_new}" lexbor_select_fixed_match)
    if(lexbor_select_fixed_match EQUAL -1)
        message(FATAL_ERROR
            "Lexbor select_element.c does not match the expected v3.0.0 source or the patched form; "
            "the compatibility patch was not applied. Verify the selected Lexbor source revision.")
    endif()
    message(STATUS "Lexbor select-element fix is already present in the selected source.")
endif()
