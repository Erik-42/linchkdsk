# Tests for linchkdsk

cmake_minimum_required(VERSION 3.16)

# Test utilities - link with main sources
add_executable(test_bitmap test_bitmap.c
    ../src/bitmap.c ../src/utils.c ../src/volume.c
)
target_include_directories(test_bitmap PRIVATE ${CMAKE_SOURCE_DIR}/include ${NTFS3G_INCLUDE_DIRS})
target_compile_options(test_bitmap PRIVATE -D_FILE_OFFSET_BITS=64 -D_GNU_SOURCE)
if(NTFS3G_FOUND)
    target_link_directories(test_bitmap PRIVATE ${NTFS3G_LIBRARY_DIRS})
    target_link_libraries(test_bitmap ${NTFS3G_LIBRARIES})
    target_compile_options(test_bitmap PRIVATE ${NTFS3G_CFLAGS_OTHER})
endif()
target_link_libraries(test_bitmap rt dl)

add_executable(test_mft test_mft.c
    ../src/mft_walk.c ../src/utils.c ../src/volume.c
)
target_include_directories(test_mft PRIVATE ${CMAKE_SOURCE_DIR}/include ${NTFS3G_INCLUDE_DIRS})
target_compile_options(test_mft PRIVATE -D_FILE_OFFSET_BITS=64 -D_GNU_SOURCE)
if(NTFS3G_FOUND)
    target_link_directories(test_mft PRIVATE ${NTFS3G_LIBRARY_DIRS})
    target_link_libraries(test_mft ${NTFS3G_LIBRARIES})
    target_compile_options(test_mft PRIVATE ${NTFS3G_CFLAGS_OTHER})
endif()
target_link_libraries(test_mft rt dl)

add_executable(test_logfile test_logfile.c
    ../src/logfile.c ../src/bitmap.c ../src/raw.c ../src/utils.c ../src/volume.c
)
target_include_directories(test_logfile PRIVATE ${CMAKE_SOURCE_DIR}/include ${NTFS3G_INCLUDE_DIRS})
target_compile_options(test_logfile PRIVATE -D_FILE_OFFSET_BITS=64 -D_GNU_SOURCE)
if(NTFS3G_FOUND)
    target_link_directories(test_logfile PRIVATE ${NTFS3G_LIBRARY_DIRS})
    target_link_libraries(test_logfile ${NTFS3G_LIBRARIES})
    target_compile_options(test_logfile PRIVATE ${NTFS3G_CFLAGS_OTHER})
endif()
target_link_libraries(test_logfile rt dl)

add_executable(test_index test_index.c
    ../src/index_walk.c ../src/utils.c ../src/volume.c
)
target_include_directories(test_index PRIVATE ${CMAKE_SOURCE_DIR}/include ${NTFS3G_INCLUDE_DIRS})
target_compile_options(test_index PRIVATE -D_FILE_OFFSET_BITS=64 -D_GNU_SOURCE)
if(NTFS3G_FOUND)
    target_link_directories(test_index PRIVATE ${NTFS3G_LIBRARY_DIRS})
    target_link_libraries(test_index ${NTFS3G_LIBRARIES})
    target_compile_options(test_index PRIVATE ${NTFS3G_CFLAGS_OTHER})
endif()
target_link_libraries(test_index rt dl)

add_executable(test_raw test_raw.c
    ../src/raw.c ../src/utils.c
)
target_include_directories(test_raw PRIVATE ${CMAKE_SOURCE_DIR}/include ${NTFS3G_INCLUDE_DIRS})
target_compile_options(test_raw PRIVATE -D_FILE_OFFSET_BITS=64 -D_GNU_SOURCE)
if(NTFS3G_FOUND)
    target_link_directories(test_raw PRIVATE ${NTFS3G_LIBRARY_DIRS})
    target_link_libraries(test_raw ${NTFS3G_LIBRARIES})
    target_compile_options(test_raw PRIVATE ${NTFS3G_CFLAGS_OTHER})
endif()
target_link_libraries(test_raw rt dl pthread)

# Add tests
add_test(NAME test_bitmap COMMAND test_bitmap)
add_test(NAME test_mft COMMAND test_mft)
add_test(NAME test_logfile COMMAND test_logfile)
add_test(NAME test_index COMMAND test_index)
add_test(NAME test_raw COMMAND test_raw)