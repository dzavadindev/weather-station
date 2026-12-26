cmake_minimum_required(VERSION 3.22)
project(data_collection LANGUAGES C)
find_package(SQLite3 REQUIRED)
find_package(CURL QUIET)
if(NOT CURL_FOUND)
    message(WARNING "libcurl development files not found: uploader target disabled (install libcurl4-openssl-dev)")
endif()

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

add_library(oregon_v3 STATIC src/oregon_v3.c)
target_include_directories(oregon_v3 PUBLIC src)

add_library(storage STATIC src/storage.c)
target_include_directories(storage PUBLIC src)
target_link_libraries(storage PUBLIC SQLite::SQLite3)

add_executable(receiver src/receiver.c)
target_link_libraries(receiver PRIVATE oregon_v3 storage)

if(CURL_FOUND)
    add_library(upload_storage STATIC src/upload_storage.c)
    target_include_directories(upload_storage PUBLIC src)
    target_link_libraries(upload_storage PUBLIC SQLite::SQLite3)
    add_executable(uploader src/uploader.c)
    target_link_libraries(uploader PRIVATE upload_storage CURL::libcurl)
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(test_oregon_v3 tests/test_oregon_v3.c)
    target_link_libraries(test_oregon_v3 PRIVATE oregon_v3)
    add_test(NAME oregon_v3 COMMAND test_oregon_v3)
    set_tests_properties(oregon_v3 PROPERTIES
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

    add_executable(test_receiver tests/test_receiver.c)
    target_link_libraries(test_receiver PRIVATE oregon_v3 storage)
    add_test(NAME receiver_edges COMMAND test_receiver)

    add_executable(test_storage tests/test_storage.c)
    target_link_libraries(test_storage PRIVATE storage)
    add_test(NAME storage COMMAND test_storage)
    if(CURL_FOUND)
        find_package(Python3 COMPONENTS Interpreter QUIET)
        if(Python3_Interpreter_FOUND)
            add_test(NAME uploader COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_uploader.py $<TARGET_FILE:uploader>)
        endif()
    endif()
endif()
