# Westeros Main L1 Test Suite
# All files (source, test, and mock) are from the current repository

cmake_minimum_required(VERSION 3.14)

message(STATUS "Configuring Westeros Main component...")

# Validate paths
if(NOT DEFINED WESTEROS_MAIN_SRC_ROOT)
    message(FATAL_ERROR "WESTEROS_MAIN_SRC_ROOT must be defined")
endif()

# Test and mock files are in the current repository
set(WESTEROS_MAIN_TEST_DIR "${CMAKE_CURRENT_SOURCE_DIR}/tests/L1")
set(WESTEROS_MAIN_MOCK_DIR "${CMAKE_CURRENT_SOURCE_DIR}/tests/mocks")

# Note: WESTEROS_MAIN_SRC_ROOT is already resolved as absolute path in parent CMakeLists.txt
# Validation will occur during add_executable when source files are used

# Source files from local repository
set(WESTEROS_MAIN_SOURCES
    ${WESTEROS_MAIN_SRC_ROOT}/westeros-compositor.cpp
    ${WESTEROS_MAIN_SRC_ROOT}/westeros-render.cpp
    ${WESTEROS_MAIN_SRC_ROOT}/westeros-nested.cpp
)

# L1 Test executables
if(GTest_FOUND OR GTEST_FOUND)
    # Westeros Compositor + Render L1 tests
    add_executable(test_westeros_main_l1
        ${WESTEROS_MAIN_TEST_DIR}/westeros_main_test.cpp
        ${WESTEROS_MAIN_SRC_ROOT}/westeros-compositor.cpp
        ${WESTEROS_MAIN_SRC_ROOT}/westeros-render.cpp
        ${WESTEROS_MAIN_SRC_ROOT}/westeros-nested.cpp
        ${WESTEROS_MAIN_MOCK_DIR}/wayland-server-mock.cpp
        ${WESTEROS_MAIN_MOCK_DIR}/wayland-client-mock.cpp
        ${WESTEROS_MAIN_MOCK_DIR}/simpleshell-mock.cpp
        ${WESTEROS_MAIN_MOCK_DIR}/egl-mock.cpp
        ${WESTEROS_MAIN_MOCK_DIR}/xkbcommon-mock.cpp
        ${WESTEROS_MAIN_MOCK_DIR}/gstreamer-mock.cpp
    )
    
    target_include_directories(test_westeros_main_l1 PRIVATE
        ${WESTEROS_MAIN_SRC_ROOT}  # For source files
        ${WESTEROS_MAIN_SRC_ROOT}/simpleshell  # For simpleshell headers
        ${WESTEROS_MAIN_SRC_ROOT}/simplebuffer  # For simplebuffer headers
        ${WESTEROS_MAIN_SRC_ROOT}/linux-dmabuf  # For linux-dmabuf headers
        ${WESTEROS_MAIN_SRC_ROOT}/linux-expsync  # For linux-expsync headers
        ${WESTEROS_MAIN_MOCK_DIR}  # For mock headers
        ${WESTEROS_MAIN_SRC_ROOT}/protocol  # For protocol headers
        ${CMAKE_SOURCE_DIR}/common/include  # For common test utilities
    )
    
    target_link_libraries(test_westeros_main_l1
        westeros-test-common
        GTest::gtest
        GTest::gtest_main
        GTest::gmock
        ${CMAKE_DL_LIBS}
        pthread
    )
    
    # Add UNIT_TEST definition for test build
    target_compile_definitions(test_westeros_main_l1 PRIVATE 
        UNIT_TEST
        USE_XDG_STABLE  # Use XDG stable protocol version
        WESTEROS_HAVE_WAYLAND_EGL  # Enable Wayland EGL support
    )

    # The L1 target compiles production translation units directly. These
    # units use GNU variadic-macro syntax and contain static protocol handlers
    # that are intentionally not exercised by every test executable.
    target_compile_options(test_westeros_main_l1 PRIVATE
        -Wno-error
        -Wno-c++20-extensions
        -Wno-unused-function
        -Wno-unused-parameter
        -Wno-unused-variable
        -Wno-missing-field-initializers
        -Wno-format
        -Wno-type-limits
    )
    
    # Enable coverage for the source files being tested
    if(ENABLE_COVERAGE)
        target_compile_options(test_westeros_main_l1 PRIVATE --coverage -fprofile-arcs -ftest-coverage)
        target_link_options(test_westeros_main_l1 PRIVATE --coverage)
    endif()
    
    add_test(NAME WesterosMainL1Tests COMMAND test_westeros_main_l1)
    set_tests_properties(WesterosMainL1Tests PROPERTIES
        TIMEOUT 300
        LABELS "L1;WesterosMain;Component"
    )
    
    message(STATUS "    ✓ Westeros Main L1 tests configured")
    
    # Westeros Nested L1 tests
    add_executable(test_westeros_nested_l1
        ${WESTEROS_MAIN_TEST_DIR}/westeros_nested_test.cpp
        ${WESTEROS_MAIN_SRC_ROOT}/westeros-nested.cpp
        ${WESTEROS_MAIN_SRC_ROOT}/westeros-compositor.cpp
        ${WESTEROS_MAIN_SRC_ROOT}/westeros-render.cpp
        ${WESTEROS_MAIN_MOCK_DIR}/wayland-server-mock.cpp
        ${WESTEROS_MAIN_MOCK_DIR}/wayland-client-mock.cpp
        ${WESTEROS_MAIN_MOCK_DIR}/simpleshell-mock.cpp
        ${WESTEROS_MAIN_MOCK_DIR}/egl-mock.cpp
        ${WESTEROS_MAIN_MOCK_DIR}/xkbcommon-mock.cpp
        ${WESTEROS_MAIN_MOCK_DIR}/gstreamer-mock.cpp
    )
    
    target_include_directories(test_westeros_nested_l1 PRIVATE
        ${WESTEROS_MAIN_SRC_ROOT}  # For source files
        ${WESTEROS_MAIN_SRC_ROOT}/simpleshell  # For simpleshell headers
        ${WESTEROS_MAIN_SRC_ROOT}/simplebuffer  # For simplebuffer headers
        ${WESTEROS_MAIN_SRC_ROOT}/linux-dmabuf  # For linux-dmabuf headers
        ${WESTEROS_MAIN_SRC_ROOT}/linux-expsync  # For linux-expsync headers
        ${WESTEROS_MAIN_MOCK_DIR}  # For mock headers
        ${WESTEROS_MAIN_SRC_ROOT}/protocol  # For protocol headers
        ${CMAKE_SOURCE_DIR}/common/include  # For common test utilities
    )
    
    target_link_libraries(test_westeros_nested_l1
        westeros-test-common
        GTest::gtest
        GTest::gtest_main
        GTest::gmock
        ${CMAKE_DL_LIBS}
        pthread
    )
    
    # Add UNIT_TEST definition for test build
    target_compile_definitions(test_westeros_nested_l1 PRIVATE 
        UNIT_TEST
        USE_XDG_STABLE  # Use XDG stable protocol version
        WESTEROS_HAVE_WAYLAND_EGL  # Enable Wayland EGL support
    )

    # Match the main L1 target: production sources are compiled into this
    # executable and contain intentional unused protocol handlers.
    target_compile_options(test_westeros_nested_l1 PRIVATE
        -Wno-error
        -Wno-c++20-extensions
        -Wno-unused-function
        -Wno-unused-parameter
        -Wno-unused-variable
        -Wno-missing-field-initializers
        -Wno-format
        -Wno-type-limits
    )
    
    # Enable coverage for the source files being tested
    if(ENABLE_COVERAGE)
        target_compile_options(test_westeros_nested_l1 PRIVATE --coverage -fprofile-arcs -ftest-coverage)
        target_link_options(test_westeros_nested_l1 PRIVATE --coverage)
    endif()
    
    add_test(NAME WesterosNestedL1Tests COMMAND test_westeros_nested_l1)
    set_tests_properties(WesterosNestedL1Tests PROPERTIES
        TIMEOUT 300
        LABELS "L1;WesterosMain;Nested;Component"
    )
    
    message(STATUS "    ✓ Westeros Nested L1 tests configured")

    # Westeros frame callback ownership L1 tests. The test file includes
    # westeros-compositor.cpp directly to reach its static protocol handlers,
    # so the compositor source is not listed here.
    add_executable(test_westeros_frame_callback_l1
        ${WESTEROS_MAIN_TEST_DIR}/westeros_frame_callback_test.cpp
        ${WESTEROS_MAIN_SRC_ROOT}/westeros-render.cpp
        ${WESTEROS_MAIN_SRC_ROOT}/westeros-nested.cpp
        ${WESTEROS_MAIN_MOCK_DIR}/wayland-server-mock.cpp
        ${WESTEROS_MAIN_MOCK_DIR}/wayland-client-mock.cpp
        ${WESTEROS_MAIN_MOCK_DIR}/simpleshell-mock.cpp
        ${WESTEROS_MAIN_MOCK_DIR}/egl-mock.cpp
        ${WESTEROS_MAIN_MOCK_DIR}/xkbcommon-mock.cpp
        ${WESTEROS_MAIN_MOCK_DIR}/gstreamer-mock.cpp
    )

    target_include_directories(test_westeros_frame_callback_l1 PRIVATE
        ${WESTEROS_MAIN_SRC_ROOT}  # For source files
        ${WESTEROS_MAIN_SRC_ROOT}/simpleshell  # For simpleshell headers
        ${WESTEROS_MAIN_SRC_ROOT}/simplebuffer  # For simplebuffer headers
        ${WESTEROS_MAIN_SRC_ROOT}/linux-dmabuf  # For linux-dmabuf headers
        ${WESTEROS_MAIN_SRC_ROOT}/linux-expsync  # For linux-expsync headers
        ${WESTEROS_MAIN_MOCK_DIR}  # For mock headers
        ${WESTEROS_MAIN_SRC_ROOT}/protocol  # For protocol headers
        ${CMAKE_SOURCE_DIR}/common/include  # For common test utilities
    )

    target_link_libraries(test_westeros_frame_callback_l1
        westeros-test-common
        GTest::gtest
        GTest::gtest_main
        GTest::gmock
        ${CMAKE_DL_LIBS}
        pthread
    )

    target_compile_definitions(test_westeros_frame_callback_l1 PRIVATE
        UNIT_TEST
        USE_XDG_STABLE  # Use XDG stable protocol version
        WESTEROS_HAVE_WAYLAND_EGL  # Enable Wayland EGL support
    )

    target_compile_options(test_westeros_frame_callback_l1 PRIVATE
        -Wno-error
        -Wno-c++20-extensions
        -Wno-unused-function
        -Wno-unused-parameter
        -Wno-unused-variable
        -Wno-missing-field-initializers
        -Wno-format
        -Wno-type-limits
    )

    if(ENABLE_COVERAGE)
        target_compile_options(test_westeros_frame_callback_l1 PRIVATE --coverage -fprofile-arcs -ftest-coverage)
        target_link_options(test_westeros_frame_callback_l1 PRIVATE --coverage)
    endif()

    add_test(NAME WesterosFrameCallbackL1Tests COMMAND test_westeros_frame_callback_l1)
    set_tests_properties(WesterosFrameCallbackL1Tests PROPERTIES
        TIMEOUT 300
        LABELS "L1;WesterosMain;Component"
    )

    message(STATUS "    ✓ Westeros Frame Callback L1 tests configured")

    # Westeros invalidate callback L1 tests. The test file includes
    # westeros-compositor.cpp directly to reach its static protocol handlers,
    # so the compositor source is not listed here.
    add_executable(test_westeros_invalidate_l1
        ${WESTEROS_MAIN_TEST_DIR}/westeros_invalidate_test.cpp
        ${WESTEROS_MAIN_SRC_ROOT}/westeros-render.cpp
        ${WESTEROS_MAIN_SRC_ROOT}/westeros-nested.cpp
        ${WESTEROS_MAIN_MOCK_DIR}/wayland-server-mock.cpp
        ${WESTEROS_MAIN_MOCK_DIR}/wayland-client-mock.cpp
        ${WESTEROS_MAIN_MOCK_DIR}/simpleshell-mock.cpp
        ${WESTEROS_MAIN_MOCK_DIR}/egl-mock.cpp
        ${WESTEROS_MAIN_MOCK_DIR}/xkbcommon-mock.cpp
        ${WESTEROS_MAIN_MOCK_DIR}/gstreamer-mock.cpp
    )

    target_include_directories(test_westeros_invalidate_l1 PRIVATE
        ${WESTEROS_MAIN_SRC_ROOT}  # For source files
        ${WESTEROS_MAIN_SRC_ROOT}/simpleshell  # For simpleshell headers
        ${WESTEROS_MAIN_SRC_ROOT}/simplebuffer  # For simplebuffer headers
        ${WESTEROS_MAIN_SRC_ROOT}/linux-dmabuf  # For linux-dmabuf headers
        ${WESTEROS_MAIN_SRC_ROOT}/linux-expsync  # For linux-expsync headers
        ${WESTEROS_MAIN_MOCK_DIR}  # For mock headers
        ${WESTEROS_MAIN_SRC_ROOT}/protocol  # For protocol headers
        ${CMAKE_SOURCE_DIR}/common/include  # For common test utilities
    )

    target_link_libraries(test_westeros_invalidate_l1
        westeros-test-common
        GTest::gtest
        GTest::gtest_main
        GTest::gmock
        ${CMAKE_DL_LIBS}
        pthread
    )

    target_compile_definitions(test_westeros_invalidate_l1 PRIVATE
        UNIT_TEST
        USE_XDG_STABLE  # Use XDG stable protocol version
        WESTEROS_HAVE_WAYLAND_EGL  # Enable Wayland EGL support
    )

    target_compile_options(test_westeros_invalidate_l1 PRIVATE
        -Wno-error
        -Wno-c++20-extensions
        -Wno-unused-function
        -Wno-unused-parameter
        -Wno-unused-variable
        -Wno-missing-field-initializers
        -Wno-format
        -Wno-type-limits
    )

    if(ENABLE_COVERAGE)
        target_compile_options(test_westeros_invalidate_l1 PRIVATE --coverage -fprofile-arcs -ftest-coverage)
        target_link_options(test_westeros_invalidate_l1 PRIVATE --coverage)
    endif()

    add_test(NAME WesterosInvalidateL1Tests COMMAND test_westeros_invalidate_l1)
    set_tests_properties(WesterosInvalidateL1Tests PROPERTIES
        TIMEOUT 300
        LABELS "L1;WesterosMain;Component;Threading"
    )

    message(STATUS "    ✓ Westeros Invalidate L1 tests configured")

    # Westeros vpc surface lifecycle and input event queue L1 tests. Like the
    # frame callback tests, the file includes westeros-compositor.cpp directly
    # to reach its static handlers, so the compositor source is not listed here.
    add_executable(test_westeros_vpc_eventqueue_l1
        ${WESTEROS_MAIN_TEST_DIR}/westeros_vpc_eventqueue_test.cpp
        ${WESTEROS_MAIN_SRC_ROOT}/westeros-render.cpp
        ${WESTEROS_MAIN_SRC_ROOT}/westeros-nested.cpp
        ${WESTEROS_MAIN_MOCK_DIR}/wayland-server-mock.cpp
        ${WESTEROS_MAIN_MOCK_DIR}/wayland-client-mock.cpp
        ${WESTEROS_MAIN_MOCK_DIR}/simpleshell-mock.cpp
        ${WESTEROS_MAIN_MOCK_DIR}/egl-mock.cpp
        ${WESTEROS_MAIN_MOCK_DIR}/xkbcommon-mock.cpp
        ${WESTEROS_MAIN_MOCK_DIR}/gstreamer-mock.cpp
    )

    target_include_directories(test_westeros_vpc_eventqueue_l1 PRIVATE
        ${WESTEROS_MAIN_SRC_ROOT}  # For source files
        ${WESTEROS_MAIN_SRC_ROOT}/simpleshell  # For simpleshell headers
        ${WESTEROS_MAIN_SRC_ROOT}/simplebuffer  # For simplebuffer headers
        ${WESTEROS_MAIN_SRC_ROOT}/linux-dmabuf  # For linux-dmabuf headers
        ${WESTEROS_MAIN_SRC_ROOT}/linux-expsync  # For linux-expsync headers
        ${WESTEROS_MAIN_MOCK_DIR}  # For mock headers
        ${WESTEROS_MAIN_SRC_ROOT}/protocol  # For protocol headers
        ${CMAKE_SOURCE_DIR}/common/include  # For common test utilities
    )

    target_link_libraries(test_westeros_vpc_eventqueue_l1
        westeros-test-common
        GTest::gtest
        GTest::gtest_main
        GTest::gmock
        ${CMAKE_DL_LIBS}
        pthread
    )

    target_compile_definitions(test_westeros_vpc_eventqueue_l1 PRIVATE
        UNIT_TEST
        USE_XDG_STABLE  # Use XDG stable protocol version
        WESTEROS_HAVE_WAYLAND_EGL  # Enable Wayland EGL support
    )

    target_compile_options(test_westeros_vpc_eventqueue_l1 PRIVATE
        -Wno-error
        -Wno-c++20-extensions
        -Wno-unused-function
        -Wno-unused-parameter
        -Wno-unused-variable
        -Wno-missing-field-initializers
        -Wno-format
        -Wno-type-limits
    )

    if(ENABLE_COVERAGE)
        target_compile_options(test_westeros_vpc_eventqueue_l1 PRIVATE --coverage -fprofile-arcs -ftest-coverage)
        target_link_options(test_westeros_vpc_eventqueue_l1 PRIVATE --coverage)
    endif()

    add_test(NAME WesterosVpcEventQueueL1Tests COMMAND test_westeros_vpc_eventqueue_l1)
    set_tests_properties(WesterosVpcEventQueueL1Tests PROPERTIES
        TIMEOUT 300
        LABELS "L1;WesterosMain;Component"
    )

    message(STATUS "    ✓ Westeros vpc and event queue L1 tests configured")

    # The test includes the compositor to exercise its static graphics handlers.
    add_executable(test_westeros_surface_paths_l1
        ${WESTEROS_MAIN_TEST_DIR}/westeros_surface_paths_test.cpp
        ${WESTEROS_MAIN_SRC_ROOT}/westeros-render.cpp
        ${WESTEROS_MAIN_SRC_ROOT}/westeros-nested.cpp
        ${WESTEROS_MAIN_MOCK_DIR}/wayland-server-mock.cpp
        ${WESTEROS_MAIN_MOCK_DIR}/wayland-client-mock.cpp
        ${WESTEROS_MAIN_MOCK_DIR}/simpleshell-mock.cpp
        ${WESTEROS_MAIN_MOCK_DIR}/egl-mock.cpp
        ${WESTEROS_MAIN_MOCK_DIR}/xkbcommon-mock.cpp
        ${WESTEROS_MAIN_MOCK_DIR}/gstreamer-mock.cpp
    )
    target_include_directories(test_westeros_surface_paths_l1 PRIVATE
        ${WESTEROS_MAIN_SRC_ROOT}
        ${WESTEROS_MAIN_SRC_ROOT}/simpleshell
        ${WESTEROS_MAIN_SRC_ROOT}/simplebuffer
        ${WESTEROS_MAIN_SRC_ROOT}/linux-dmabuf
        ${WESTEROS_MAIN_SRC_ROOT}/linux-expsync
        ${WESTEROS_MAIN_MOCK_DIR}
        ${WESTEROS_MAIN_SRC_ROOT}/protocol
        ${CMAKE_SOURCE_DIR}/common/include
    )
    target_link_libraries(test_westeros_surface_paths_l1
        westeros-test-common GTest::gtest GTest::gtest_main GTest::gmock
        ${CMAKE_DL_LIBS} pthread
    )
    target_compile_definitions(test_westeros_surface_paths_l1 PRIVATE
        UNIT_TEST USE_XDG_STABLE WESTEROS_HAVE_WAYLAND_EGL
    )
    target_compile_options(test_westeros_surface_paths_l1 PRIVATE
        -Wno-error -Wno-c++20-extensions -Wno-unused-function
        -Wno-unused-parameter -Wno-unused-variable -Wno-missing-field-initializers
        -Wno-format -Wno-type-limits
    )
    # Isolate startup's /tmp scan from the host filesystem.
    target_link_options(test_westeros_surface_paths_l1 PRIVATE
        -Wl,--wrap=opendir -Wl,--wrap=eventfd
    )
    if(ENABLE_COVERAGE)
        target_compile_options(test_westeros_surface_paths_l1 PRIVATE --coverage -fprofile-arcs -ftest-coverage)
        target_link_options(test_westeros_surface_paths_l1 PRIVATE --coverage)
    endif()
    add_test(NAME WesterosSurfacePathsL1Tests COMMAND test_westeros_surface_paths_l1)
    set_tests_properties(WesterosSurfacePathsL1Tests PROPERTIES
        TIMEOUT 60
        LABELS "L1;WesterosMain;Component"
    )

    # Compile each real renderer in its own executable with hardware-free mocks.
    find_path(WESTEROS_RENDERER_EGL_INCLUDE_DIR EGL/egl.h HINTS ${EGL_INCLUDE_DIRS})
    find_path(WESTEROS_RENDERER_GLES_INCLUDE_DIR GLES2/gl2.h HINTS ${GLES_INCLUDE_DIRS})
    if(NOT WESTEROS_RENDERER_EGL_INCLUDE_DIR OR NOT WESTEROS_RENDERER_GLES_INCLUDE_DIR)
        message(FATAL_ERROR
            "Renderer L1 tests require EGL/GLES development headers. "
            "On Ubuntu install libegl1-mesa-dev and libgles2-mesa-dev.")
    endif()
    foreach(renderer_kind IN ITEMS gl embedded)
        set(renderer_target "test_westeros_render_${renderer_kind}_l1")
        add_executable(${renderer_target}
            ${WESTEROS_MAIN_TEST_DIR}/westeros_renderer_test.cpp
            ${WESTEROS_MAIN_SRC_ROOT}/westeros-render.cpp
            ${WESTEROS_MAIN_MOCK_DIR}/renderer-graphics-mock.cpp
        )
        target_include_directories(${renderer_target} PRIVATE
            ${WESTEROS_MAIN_MOCK_DIR}
            ${WESTEROS_MAIN_SRC_ROOT}
            ${WESTEROS_RENDERER_EGL_INCLUDE_DIR}
            ${WESTEROS_RENDERER_GLES_INCLUDE_DIR}
            ${WAYLAND_INCLUDE_DIRS}
        )
        target_compile_definitions(${renderer_target} PRIVATE
            UNIT_TEST WESTEROS_HAVE_WAYLAND_EGL
        )
        if(renderer_kind STREQUAL "embedded")
            target_compile_definitions(${renderer_target} PRIVATE TEST_EMBEDDED_RENDERER)
            set(renderer_test_name WesterosRenderEmbeddedL1Tests)
        else()
            set(renderer_test_name WesterosRenderGLL1Tests)
        endif()
        target_compile_options(${renderer_target} PRIVATE
            -Wno-error -Wno-c++20-extensions -Wno-unused-function
            -Wno-unused-parameter -Wno-unused-variable
        )
        target_link_libraries(${renderer_target} PRIVATE
            GTest::gtest GTest::gtest_main ${CMAKE_DL_LIBS}
        )
        target_link_options(${renderer_target} PRIVATE -Wl,--wrap=gettimeofday)
        if(ENABLE_COVERAGE)
            target_compile_options(${renderer_target} PRIVATE --coverage -fprofile-arcs -ftest-coverage)
            target_link_options(${renderer_target} PRIVATE --coverage)
        endif()
        add_test(NAME ${renderer_test_name} COMMAND ${renderer_target})
        set_tests_properties(${renderer_test_name} PROPERTIES
            TIMEOUT 60
            LABELS "L1;WesterosMain;Renderer;Component"
        )
    endforeach()

    # Westeros explicit-sync buffer_release L1 tests. Builds the compositor with
    # ENABLE_LEXPSYNCPROTOCOL, as on device, so westeros-linux-expsync.cpp is
    # included into westeros-compositor.cpp. The explicit-sync protocol mocks
    # come from the linux-explicit-sync suite; that directory is listed last so
    # every other header still resolves as in the other targets.
    set(WESTEROS_EXPSYNC_RELEASE_TEST
        "${WESTEROS_MAIN_TEST_DIR}/westeros_expsync_release_test.cpp")
    if(EXISTS "${WESTEROS_EXPSYNC_RELEASE_TEST}")
        set(WESTEROS_EXPSYNC_MOCK_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../linux-explicit-sync/tests/mocks")

        add_executable(test_westeros_expsync_release_l1
            ${WESTEROS_EXPSYNC_RELEASE_TEST}
            ${WESTEROS_MAIN_SRC_ROOT}/westeros-render.cpp
            ${WESTEROS_MAIN_SRC_ROOT}/westeros-nested.cpp
            ${WESTEROS_MAIN_MOCK_DIR}/wayland-server-mock.cpp
            ${WESTEROS_MAIN_MOCK_DIR}/wayland-client-mock.cpp
            ${WESTEROS_MAIN_MOCK_DIR}/simpleshell-mock.cpp
            ${WESTEROS_MAIN_MOCK_DIR}/egl-mock.cpp
            ${WESTEROS_MAIN_MOCK_DIR}/xkbcommon-mock.cpp
            ${WESTEROS_MAIN_MOCK_DIR}/gstreamer-mock.cpp
            ${WESTEROS_EXPSYNC_MOCK_DIR}/linux-explicit-synchronization-protocol.c
        )

        target_include_directories(test_westeros_expsync_release_l1 PRIVATE
            ${WESTEROS_MAIN_SRC_ROOT}  # For source files
            ${WESTEROS_MAIN_SRC_ROOT}/simpleshell  # For simpleshell headers
            ${WESTEROS_MAIN_SRC_ROOT}/simplebuffer  # For simplebuffer headers
            ${WESTEROS_MAIN_SRC_ROOT}/linux-dmabuf  # For linux-dmabuf headers
            ${WESTEROS_MAIN_SRC_ROOT}/linux-expsync  # For linux-expsync headers
            ${WESTEROS_MAIN_MOCK_DIR}  # For mock headers
            ${WESTEROS_MAIN_SRC_ROOT}/protocol  # For protocol headers
            ${CMAKE_SOURCE_DIR}/common/include  # For common test utilities
            ${WESTEROS_EXPSYNC_MOCK_DIR}  # For the explicit-sync protocol mock header
        )

        target_link_libraries(test_westeros_expsync_release_l1
            westeros-test-common
            GTest::gtest
            GTest::gtest_main
            GTest::gmock
            ${CMAKE_DL_LIBS}
            pthread
        )

        target_compile_definitions(test_westeros_expsync_release_l1 PRIVATE
            UNIT_TEST
            ENABLE_LEXPSYNCPROTOCOL  # As on device
            USE_XDG_STABLE  # Use XDG stable protocol version
            WESTEROS_HAVE_WAYLAND_EGL  # Enable Wayland EGL support
        )

        target_compile_options(test_westeros_expsync_release_l1 PRIVATE
            -Wno-error
            -Wno-c++20-extensions
            -Wno-unused-function
            -Wno-unused-parameter
            -Wno-unused-variable
            -Wno-missing-field-initializers
            -Wno-format
            -Wno-type-limits
        )

        if(ENABLE_COVERAGE)
            target_compile_options(test_westeros_expsync_release_l1 PRIVATE --coverage -fprofile-arcs -ftest-coverage)
            target_link_options(test_westeros_expsync_release_l1 PRIVATE --coverage)
        endif()

        add_test(NAME WesterosExpSyncReleaseL1Tests COMMAND test_westeros_expsync_release_l1)
        set_tests_properties(WesterosExpSyncReleaseL1Tests PROPERTIES
            TIMEOUT 300
            LABELS "L1;WesterosMain;Component"
        )

        message(STATUS "    ✓ Westeros explicit-sync release L1 tests configured")
    else()
        message(WARNING
            "Skipping Westeros explicit-sync release L1 tests: "
            "${WESTEROS_EXPSYNC_RELEASE_TEST} was not found")
    endif()
endif()

message(STATUS "    ✓ Westeros Main test suite configured")

if(ENABLE_FUZZING)
    add_executable(fuzz_wl_shm
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/fuzz/westeros_shm_fuzz.cpp
        ${WESTEROS_MAIN_SRC_ROOT}/westeros-render.cpp
        ${WESTEROS_MAIN_SRC_ROOT}/westeros-nested.cpp
        ${WESTEROS_MAIN_MOCK_DIR}/wayland-server-mock.cpp
        ${WESTEROS_MAIN_MOCK_DIR}/wayland-client-mock.cpp
        ${WESTEROS_MAIN_MOCK_DIR}/simpleshell-mock.cpp
        ${WESTEROS_MAIN_MOCK_DIR}/egl-mock.cpp
        ${WESTEROS_MAIN_MOCK_DIR}/xkbcommon-mock.cpp
        ${WESTEROS_MAIN_MOCK_DIR}/gstreamer-mock.cpp
    )
    target_include_directories(fuzz_wl_shm PRIVATE
        ${WESTEROS_MAIN_SRC_ROOT}
        ${WESTEROS_MAIN_SRC_ROOT}/simpleshell
        ${WESTEROS_MAIN_SRC_ROOT}/simplebuffer
        ${WESTEROS_MAIN_SRC_ROOT}/linux-dmabuf
        ${WESTEROS_MAIN_SRC_ROOT}/linux-expsync
        ${WESTEROS_MAIN_MOCK_DIR}
        ${WESTEROS_MAIN_SRC_ROOT}/protocol
        ${CMAKE_SOURCE_DIR}/common/include
    )
    target_compile_definitions(fuzz_wl_shm PRIVATE UNIT_TEST USE_XDG_STABLE WESTEROS_HAVE_WAYLAND_EGL)
    target_compile_options(fuzz_wl_shm PRIVATE
        -fsanitize=fuzzer,address,undefined
        -Wno-error
        -Wno-c++20-extensions
        -Wno-unused-function
        -Wno-unused-parameter
        -Wno-unused-variable
        -Wno-missing-field-initializers
        -Wno-format
        -Wno-type-limits
    )
    target_link_options(fuzz_wl_shm PRIVATE -fsanitize=fuzzer,address,undefined)
    target_link_libraries(fuzz_wl_shm PRIVATE
        westeros-test-common GTest::gtest GTest::gmock ${CMAKE_DL_LIBS} pthread
    )
endif()
