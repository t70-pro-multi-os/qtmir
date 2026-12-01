add_executable(SystemCompositorDBusTest systemcompositordbus_test.cpp)

target_link_libraries(SystemCompositorDBusTest PRIVATE
    qtmirserver
    PkgConfig::MIRSERVERINTERNAL
    PkgConfig::QTDBUSTEST
    Qt::Core
    Qt::DBus
    GTest::gtest
)

add_test(NAME SystemCompositorDBus COMMAND SystemCompositorDBusTest)
