cmake_minimum_required(VERSION 3.16)
project(linchkdsk VERSION 1.0.0 LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

# Compiler warnings
set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -Wall -Wextra -Werror=implicit-function-declaration")
set(CMAKE_C_FLAGS_DEBUG "-g -O0 -DDEBUG")
set(CMAKE_C_FLAGS_RELEASE "-O2 -DNDEBUG")

# Dependencies
find_package(PkgConfig REQUIRED)
pkg_check_modules(NTFS3G libntfs-3g)
pkg_check_modules(FUSE3 fuse3)

if(NOT NTFS3G_FOUND)
    message(WARNING "libntfs-3g not found - using minimal stub implementation")
    add_definitions(-DNTFS3G_STUB)
endif()

if(NOT FUSE3_FOUND)
    message(WARNING "fuse3 not found")
endif()

# Linux headers for ntfs3 ioctls
find_path(NTFS3_INCLUDE_DIR linux/ntfs3.h
    /usr/include
    /usr/src/linux-headers-$(uname -r)/include
    /lib/modules/$(uname -r)/build/include
)
if(NOT NTFS3_INCLUDE_DIR)
    message(WARNING "ntfs3.h not found - kernel ioctls unavailable")
endif()

# Include directories
include_directories(${CMAKE_CURRENT_SOURCE_DIR}/include)
if(NTFS3G_FOUND)
    include_directories(${NTFS3G_INCLUDE_DIRS})
endif()
if(NTFS3_INCLUDE_DIR)
    include_directories(${NTFS3_INCLUDE_DIR})
endif()

# Source files
set(SOURCES
    src/main.c
    src/volume.c
    src/raw.c
    src/linchkdsk.c
    src/stage0_init.c
    src/stage1_mft.c
    src/stage2_index.c
    src/stage3_security.c
    src/stage4_data.c
    src/stage5_free.c
    src/stage7_orphan.c
    src/mft_walk.c
    src/index_walk.c
    src/bitmap.c
    src/logfile.c
    src/badclus.c
    src/utils.c
)

add_executable(linchkdsk ${SOURCES})

if(NTFS3G_FOUND)
    target_link_directories(linchkdsk PRIVATE ${NTFS3G_LIBRARY_DIRS})
    target_link_libraries(linchkdsk PRIVATE ${NTFS3G_LIBRARIES})
    target_compile_options(linchkdsk PRIVATE ${NTFS3G_CFLAGS_OTHER})
endif()

if(FUSE3_FOUND)
    target_link_libraries(linchkdsk PRIVATE ${FUSE3_LIBRARIES})
    target_compile_options(linchkdsk PRIVATE ${FUSE3_CFLAGS_OTHER})
endif()

target_link_libraries(linchkdsk PRIVATE rt dl)
target_compile_options(linchkdsk PRIVATE -D_FILE_OFFSET_BITS=64 -D_GNU_SOURCE)

# Install
install(TARGETS linchkdsk DESTINATION bin)
install(FILES man/linchkdsk.8 DESTINATION share/man/man8)
install(FILES completions/linchkdsk.bash
        DESTINATION share/bash-completion/completions
        RENAME linchkdsk)
install(FILES LICENSE README.md DESTINATION share/doc/linchkdsk)

# ------------------------------------------------------------
# Packaging (CPack): DEB, RPM and TGZ
# ------------------------------------------------------------
set(CPACK_PACKAGE_NAME "linchkdsk")
set(CPACK_PACKAGE_VENDOR "linchkdsk contributors")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY
    "NTFS filesystem check and repair (Windows chkdsk compatible)")
set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
set(CPACK_RESOURCE_FILE_LICENSE "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE")
set(CPACK_PACKAGE_CONTACT "linchkdsk contributors")
set(CPACK_STRIP_FILES ON)

set(CPACK_DEBIAN_PACKAGE_MAINTAINER "linchkdsk contributors")
set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
set(CPACK_DEBIAN_PACKAGE_DEPENDS "ntfs-3g (>= 2022.10.3)")
set(CPACK_DEBIAN_FILE_NAME DEB-DEFAULT)

set(CPACK_RPM_PACKAGE_LICENSE "MIT AND GPL-2.0-or-later")
set(CPACK_RPM_PACKAGE_REQUIRES "ntfs-3g")

set(CPACK_GENERATOR "TGZ;DEB")
include(CPack)

# Tests
enable_testing()
add_subdirectory(tests)