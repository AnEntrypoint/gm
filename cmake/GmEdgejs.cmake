set(GMNEW_EDGEJS_DIR "$ENV{GMNEW_EDGEJS_DIR}" CACHE PATH "A built edge.js tree holding src (the pinned sources) and build (its static libraries). Empty: fetch the pin from tools/edgejs/pins.json and build it.")
set(GMNEW_EDGEJS_STORE "${CMAKE_BINARY_DIR}/edgejs-git" CACHE PATH "Where the pinned edge.js commits are kept between fetches")

set(GMNEW_EDGEJS_LIBS
    libedge_cli.a libedge_runtime.a libedge_node_api.a libedge_environment_core.a
    libedge_icu_i18n.a libedge_icu_common.a libedge_icu_embedded_data.a libedge_icu_stubdata.a
    libedge_simdjson.a libedge_simdutf.a libedge_ada.a libedge_ncrypto.a libedge_brotli.a libedge_nghttp2.a libedge_zstd.a
    deps/cares/src/lib/libcares.a libedge_vendored_openssl.a deps/zlib/libz.a
    napi-quickjs/libnapi_quickjs.a quickjs/libqjs.a deps/uv/libuv.a)

if(GMNEW_EDGEJS_DIR)
    set(GMNEW_EDGEJS_SRC ${GMNEW_EDGEJS_DIR}/src)
    set(GMNEW_EDGEJS_BUILD ${GMNEW_EDGEJS_DIR}/build)
else()
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    include(ExternalProject)
    set(GMNEW_EDGEJS_ROOT ${CMAKE_BINARY_DIR}/edgejs)
    set(GMNEW_EDGEJS_SRC ${GMNEW_EDGEJS_ROOT}/src)
    set(GMNEW_EDGEJS_BUILD ${GMNEW_EDGEJS_ROOT}/build)
    file(SHA256 ${PROJECT_SOURCE_DIR}/tools/edgejs/pins.json GMNEW_EDGEJS_PINS_DIGEST)
    set(GMNEW_EDGEJS_FETCHED ${GMNEW_EDGEJS_ROOT}/fetched-${GMNEW_EDGEJS_PINS_DIGEST})
    if(NOT EXISTS ${GMNEW_EDGEJS_FETCHED})
        find_program(GMNEW_EDGEJS_PATCH patch)
        if(NOT GMNEW_EDGEJS_PATCH)
            message(FATAL_ERROR "edge.js: tools/edgejs/fetch.py applies the pinned patches with patch, which is not on PATH; install patch, or set -DGMNEW_EDGEJS_DIR to a built edge.js tree")
        endif()
        execute_process(
            COMMAND ${Python3_EXECUTABLE} -I ${PROJECT_SOURCE_DIR}/tools/edgejs/fetch.py ${GMNEW_EDGEJS_STORE} ${GMNEW_EDGEJS_SRC}
            RESULT_VARIABLE GMNEW_EDGEJS_FETCH_RESULT)
        if(NOT GMNEW_EDGEJS_FETCH_RESULT EQUAL 0)
            message(FATAL_ERROR "edge.js: the pinned sources could not be fetched and verified (tools/edgejs/fetch.py)")
        endif()
        file(WRITE ${GMNEW_EDGEJS_FETCHED} "${GMNEW_EDGEJS_PINS_DIGEST}\n")
    endif()
    set(GMNEW_EDGEJS_BYPRODUCTS)
    foreach(lib IN LISTS GMNEW_EDGEJS_LIBS)
        list(APPEND GMNEW_EDGEJS_BYPRODUCTS ${GMNEW_EDGEJS_BUILD}/${lib})
    endforeach()
    set(GMNEW_EDGEJS_FORWARDED)
    foreach(variable CMAKE_C_COMPILER_LAUNCHER CMAKE_CXX_COMPILER_LAUNCHER CMAKE_OSX_ARCHITECTURES CMAKE_OSX_DEPLOYMENT_TARGET)
        if(${variable})
            list(APPEND GMNEW_EDGEJS_FORWARDED -D${variable}=${${variable}})
        endif()
    endforeach()
    if(CMAKE_OSX_ARCHITECTURES)
        list(APPEND GMNEW_EDGEJS_FORWARDED -DCMAKE_SYSTEM_PROCESSOR=${CMAKE_OSX_ARCHITECTURES})
    endif()
    ExternalProject_Add(gm_edgejs_external
        SOURCE_DIR ${GMNEW_EDGEJS_SRC}
        BINARY_DIR ${GMNEW_EDGEJS_BUILD}
        CMAKE_GENERATOR Ninja
        CMAKE_ARGS -DCMAKE_BUILD_TYPE=Release -DEDGE_NAPI_PROVIDER=quickjs -DEDGE_BUILD_NAPI_TESTS=OFF
                   -DEDGE_QUICKJS_WEBASSEMBLY=OFF -DEDGE_BUILD_CLI=ON
                   -DCMAKE_C_COMPILER=${CMAKE_C_COMPILER} -DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}
                   ${GMNEW_EDGEJS_FORWARDED}
        BUILD_COMMAND ${CMAKE_COMMAND} --build ${GMNEW_EDGEJS_BUILD} --target edge
        INSTALL_COMMAND ""
        BUILD_BYPRODUCTS ${GMNEW_EDGEJS_BYPRODUCTS}
        USES_TERMINAL_BUILD OFF)
endif()

set(GMNEW_EDGEJS_LIB_PATHS)
foreach(lib IN LISTS GMNEW_EDGEJS_LIBS)
    list(APPEND GMNEW_EDGEJS_LIB_PATHS ${GMNEW_EDGEJS_BUILD}/${lib})
endforeach()

add_library(gm_edgejs INTERFACE)
target_include_directories(gm_edgejs SYSTEM INTERFACE
    ${GMNEW_EDGEJS_SRC}/include ${GMNEW_EDGEJS_SRC}/src ${GMNEW_EDGEJS_SRC}/napi/include ${GMNEW_EDGEJS_SRC}/deps/uv/include)
target_compile_definitions(gm_edgejs INTERFACE EDGE_EMBEDDED_NAPI_PROVIDER=1 NAPI_BUNDLED_QUICKJS=1 NAPI_EXTERN=)
if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    target_link_libraries(gm_edgejs INTERFACE ${GMNEW_EDGEJS_LIB_PATHS} ${GMNEW_EDGEJS_LIB_PATHS})
else()
    target_link_libraries(gm_edgejs INTERFACE "$<LINK_GROUP:RESCAN,${GMNEW_EDGEJS_LIB_PATHS}>")
endif()
target_link_libraries(gm_edgejs INTERFACE ${CMAKE_DL_LIBS} Threads::Threads)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_libraries(gm_edgejs INTERFACE rt m)
endif()
if(NOT GMNEW_EDGEJS_DIR)
    add_dependencies(gm_edgejs gm_edgejs_external)
endif()
