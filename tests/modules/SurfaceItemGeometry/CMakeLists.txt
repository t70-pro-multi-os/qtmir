# MirSurfaceItem's placement arithmetic (static functions): no Mir test
# framework needed, so it also builds with Mir 2, where the rest of
# WindowManager's tests do not build. With Mir 1 it is part of
# windowmanager_test.
add_executable(surfaceitemgeometry_test
    ../WindowManager/mirsurfaceitemgeometry_test.cpp
)

target_link_libraries(surfaceitemgeometry_test PRIVATE
    qtmirapplication
    Qt::QuickPrivate
    GTest::gmock_main
)

add_test(NAME SurfaceItemGeometry COMMAND surfaceitemgeometry_test)

# What MirSurfaceItem draws for protected client buffers and offers the
# window's sink, and for dma-bufs in an external-only format (YUV), rendered
# with Qt's scene graph. Needs a display to make a GLES context on (xvfb-run
# with Mesa's software renderer will do); without one it tests nothing and
# passes.
if(QT_VERSION_MAJOR EQUAL 5)
    add_executable(surfaceitem_protected_test
        protectedcontent_test.cpp
        ../../framework/fake_mirsurface.cpp
        ../../framework/fake_mirsurface.h
    )

    target_include_directories(surfaceitem_protected_test PRIVATE ${CMAKE_SOURCE_DIR}/tests/framework)

    target_link_libraries(surfaceitem_protected_test PRIVATE
        qtmirapplication
        Qt::QuickPrivate
        PkgConfig::EGL
        GTest::gtest
    )

    add_test(NAME SurfaceItemProtected COMMAND surfaceitem_protected_test)
    set_tests_properties(SurfaceItemProtected PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=xcb;QT_XCB_GL_INTEGRATION=xcb_egl;LIBGL_ALWAYS_SOFTWARE=1")
endif()
