# Dawbox serves its UI entirely from memory. JUCE 9 has no option for
# nonpersistent website data. Apply the two native WebKit settings to a
# build-local module, leaving the pinned submodule and plugin code alone.
function(dawbox_private_web_view)
    set(module "${CMAKE_CURRENT_SOURCE_DIR}/external/JUCE/modules/juce_gui_extra")
    set(local "${CMAKE_CURRENT_BINARY_DIR}/private-web-view")
    if(APPLE)
        set(browser native/juce_WebBrowserComponent_mac.mm)
        set(unit juce_gui_extra.mm)
        set(anchor "id preferences = [config.get() preferences];")
        set(replacement "[config.get() setWebsiteDataStore:[WKWebsiteDataStore nonPersistentDataStore]];\n        ${anchor}")
    else()
        set(browser native/juce_WebBrowserComponent_linux.cpp)
        set(unit juce_gui_extra.cpp)
        # Keep JUCE's runtime symbol loading, so the CLI and plugin code
        # have no WebKit dependency. An ephemeral context owns no disk store.
        set(anchor "auto* webviewWidget = WebKitSymbols::getInstance()->juce_webkit_web_view_new_with_settings (settings);")
        set(replacement [=[auto* privateContext = wk.newPrivateContext();
        auto* webviewWidget = wk.newView (privateContext);
        wk.juce_g_object_unref (privateContext);
        wk.setSettings (reinterpret_cast<WebKitWebView*> (webviewWidget), settings);]=])
    endif()

    file(READ "${module}/${browser}" original)
    string(REPLACE "${anchor}" "${replacement}" patched "${original}")
    if(patched STREQUAL original)
        message(FATAL_ERROR "Update the private WebKit integration for this JUCE revision")
    endif()
    if(NOT APPLE)
        string(REPLACE "bool isWebKitAvailable() const" [=[decltype (&webkit_web_context_new_ephemeral) newPrivateContext = nullptr;
    decltype (&webkit_web_view_new_with_context) newView = nullptr;
    decltype (&webkit_web_view_set_settings) setSettings = nullptr;

    bool isWebKitAvailable() const]=] patched "${patched}")
        string(REPLACE "return loadSymbols (webkitLib," [=[return loadSymbols (webkitLib,
                            makeSymbolBinding (newPrivateContext, "webkit_web_context_new_ephemeral"),
                            makeSymbolBinding (newView, "webkit_web_view_new_with_context"),
                            makeSymbolBinding (setSettings, "webkit_web_view_set_settings"),]=] patched "${patched}")
    endif()

    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${module}/${browser}")
    file(COPY "${module}/" DESTINATION "${local}" PATTERN "juce_WebBrowserComponent_*" EXCLUDE)
    file(CONFIGURE OUTPUT "${local}/${browser}" CONTENT "@patched@" @ONLY)
    get_target_property(sources juce_gui_extra INTERFACE_SOURCES)
    list(FIND sources "${module}/${unit}" index)
    if(index EQUAL -1)
        message(FATAL_ERROR "JUCE changed its web view source layout")
    endif()
    list(REMOVE_AT sources ${index})
    list(APPEND sources "${local}/${unit}")
    set_property(TARGET juce_gui_extra PROPERTY INTERFACE_SOURCES "${sources}")
endfunction()

dawbox_private_web_view()
