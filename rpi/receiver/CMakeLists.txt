cmake_minimum_required(VERSION 3.22)
project(data_collection LANGUAGES C)
find_package(SQLite3 REQUIRED)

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


include(CTest)
if(BUILD_TESTING)
    add_executable(test_oregon_v3 tests/oregon_v3.test.c)
    target_link_libraries(test_oregon_v3 PRIVATE oregon_v3)
    add_test(NAME oregon_v3 COMMAND test_oregon_v3)
    set_tests_properties(oregon_v3 PROPERTIES
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")

    add_executable(test_receiver tests/receiver.test.c)
    target_link_libraries(test_receiver PRIVATE oregon_v3 storage)
    add_test(NAME receiver_edges COMMAND test_receiver)

    add_executable(test_storage tests/storage.test.c)
    target_link_libraries(test_storage PRIVATE storage)
    add_test(NAME storage COMMAND test_storage)

endif()
