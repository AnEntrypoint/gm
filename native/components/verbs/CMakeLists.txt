add_library(gm_verbs STATIC verbs.cpp job.cpp text.cpp condense.cpp rows.cpp fetch.cpp wiki.cpp git.cpp sha256.cpp review.cpp code_ast.cpp ephemeral.cpp writer_lock.cpp)
target_include_directories(gm_verbs PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/../../include)
target_include_directories(gm_verbs PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../edgejs)
target_link_libraries(gm_verbs PUBLIC gm_json gm_log gm_proc Threads::Threads PRIVATE gm_runcode gm_treesitter)

