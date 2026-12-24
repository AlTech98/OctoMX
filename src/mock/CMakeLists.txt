# SPDX-License-Identifier: GPL-3.0-or-later
# mxmock: canned-data mx::Core for --demo, screenshots and UI tests (mx::createMockCore).
# Links mxapi + Qt Core only. Owner: ui-a.
# [maps-1] one file per network for the tabs of the Networks page
file(GLOB MXMOCK_MAPS CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/maps/*.cpp ${CMAKE_CURRENT_SOURCE_DIR}/maps/*.h)
add_library(mxmock STATIC
    ${MXMOCK_MAPS}
    mock_core.h
    mock_core.cpp
    mock_data.h
    mock_data.cpp
)
target_include_directories(mxmock PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(mxmock PUBLIC mxapi Qt6::Core)
