install(FILES xwayland.qtmir.desktop
    DESTINATION ${CMAKE_INSTALL_DATADIR}/applications
)
install(FILES xwayland.qtmir.png
    DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/512x512/apps
)

install(FILES unknown.qtmir.desktop
    DESTINATION ${CMAKE_INSTALL_DATADIR}/applications
)
install(FILES unknown.qtmir.png
    DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/512x512/apps
)

# The bus policy for the system compositor services qtmir provides when its
# Mir server drives the display (src/platforms/mirserver/systemcompositorservices.cpp)
install(FILES com.lomiri.SystemCompositor.qtmir.conf
    DESTINATION ${CMAKE_INSTALL_DATADIR}/dbus-1/system.d
)
