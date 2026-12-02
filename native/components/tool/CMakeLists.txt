file(GLOB GM_CHECK_SOURCES CONFIGURE_DEPENDS checks/*.cpp)
add_library(gm_tool_checks STATIC session.cpp gate.cpp ship.cpp ship_push.cpp red_report.cpp scratch.cpp driver.cpp release.cpp installed.cpp repos.cpp continue_setup.cpp ${GM_CHECK_SOURCES})
target_include_directories(gm_tool_checks PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../../include)
target_link_libraries(gm_tool_checks PUBLIC deoxidene::deoxidene gm_json gm_proc)
set_source_files_properties(checks/stamp_override.cpp PROPERTIES OBJECT_DEPENDS "${GMNEW_STAMP_HEADER}")

add_executable(gm-tool main.cpp)
target_link_libraries(gm-tool PRIVATE gm_tool_checks)
