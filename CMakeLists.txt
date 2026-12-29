cmake_minimum_required(VERSION 3.24)
project(rpmbootstrap VERSION 0.2.0 LANGUAGES C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

if(NOT CMAKE_BUILD_TYPE)
	set(CMAKE_BUILD_TYPE Release)
endif()

# ---------------------------------------------------------------------------
# options
# ---------------------------------------------------------------------------
#
# The RPM libraries are always built from source and linked statically; there is
# no system-library mode.  The options below select compile-time features of
# that build:
#
#   RPMB_CRYPTO    "openssl" (default) or "none".  "none" disables OpenPGP and
#                  serves rpm digests from libsolv's bundled hashes; note that
#                  librepo always needs libcrypto, so OpenSSL stays linked.
#                  libsolv always uses libxml2 (librepo already requires it).
#   RPMB_WITH_ZLIB     gzip/zlib compression (also hard-required by rpm)
#   RPMB_WITH_BZIP2    bzip2 payload/metadata compression
#   RPMB_WITH_LZMA     xz/lzma payload/metadata compression
#   RPMB_WITH_ZSTD     zstd payload/metadata compression
#
# Disabling a compression removes it from both librpm (payloads) and libsolv
# (repository metadata); packages/metadata using it then cannot be read.
set(RPMB_CRYPTO "openssl" CACHE STRING "Crypto backend: openssl or none")
set_property(CACHE RPMB_CRYPTO PROPERTY STRINGS openssl none)
if(NOT RPMB_CRYPTO MATCHES "^(openssl|none)$")
	message(FATAL_ERROR "RPMB_CRYPTO must be openssl or none")
endif()
option(RPMB_WITH_ZLIB "Compression support: zlib/gzip (required by rpm)" ON)
option(RPMB_WITH_BZIP2 "Compression support: bzip2" ON)
option(RPMB_WITH_LZMA "Compression support: xz/lzma" ON)
option(RPMB_WITH_ZSTD "Compression support: zstd" ON)
option(RPMB_BUILD_TESTS "Build the unit tests" ON)
set(RPMB_DEPS_SRC_DIR "" CACHE PATH
	"Optional directory containing pre-downloaded source archives (offline builds)")

configure_file(
	"${CMAKE_CURRENT_SOURCE_DIR}/cmake/rb_version.h.in"
	"${CMAKE_BINARY_DIR}/include/rb/version.h"
	@ONLY)

find_package(PkgConfig REQUIRED)
# librepo is built from source (see cmake/ExternalDeps.cmake); these are its
# external dependencies, which remain dynamic.
pkg_check_modules(GLIB2 REQUIRED glib-2.0>=2.66 gio-2.0)
pkg_check_modules(LIBXML2 REQUIRED libxml-2.0)     # librepo + libsolv
pkg_check_modules(LIBCRYPTO REQUIRED libcrypto)    # librepo + rpm
pkg_check_modules(GPGME REQUIRED gpgme)
find_package(CURL 7.52.0 REQUIRED)

set(RPMB_SOURCES
	src/main.c
	src/util.c
	src/options.c
	src/profile.c
	src/pm.c
	src/pm_util.c
	src/key.c
	src/repodl.c
	src/solve.c
	src/rpmops.c
	src/pkg.c
	src/ns.c
	src/bootstrap.c)

# ---------------------------------------------------------------------------
# statically linked RPM libraries (built from source, consumed from build trees)
# ---------------------------------------------------------------------------
include(cmake/ExternalDeps.cmake)

find_package(Lua 5.2 REQUIRED)
set(RPMB_EXTRA_LIBS
	${LUA_LIBRARIES}
	${GLIB2_LIBRARIES} ${GPGME_LIBRARIES} ${CURL_LIBRARIES}
	-lpopt -lm -lpthread ${CMAKE_DL_LIBS})
# zlib is hard-required by rpm (gzip), so it is always linked.
list(APPEND RPMB_EXTRA_LIBS -lz)
# librepo always requires libxml2 and libcrypto.
list(APPEND RPMB_EXTRA_LIBS ${LIBXML2_LIBRARIES} ${LIBCRYPTO_LIBRARIES})
if(RPMB_WITH_BZIP2)
	list(APPEND RPMB_EXTRA_LIBS -lbz2)
endif()
if(RPMB_WITH_LZMA)
	list(APPEND RPMB_EXTRA_LIBS -llzma)
endif()
if(RPMB_WITH_ZSTD)
	list(APPEND RPMB_EXTRA_LIBS -lzstd)
endif()

# ---------------------------------------------------------------------------
# target
# ---------------------------------------------------------------------------
add_executable(rpmbootstrap ${RPMB_SOURCES})
target_compile_options(rpmbootstrap PRIVATE -Wall -Wextra -Wshadow -Wpointer-arith)
if(RPMB_CRYPTO STREQUAL "none")
	target_compile_definitions(rpmbootstrap PRIVATE RPMB_NO_CRYPTO)
endif()
target_include_directories(rpmbootstrap PRIVATE include ${CMAKE_BINARY_DIR}/include)
target_include_directories(rpmbootstrap SYSTEM PRIVATE
	${RPMB_INCLUDE_DIRS}
	${GLIB2_INCLUDE_DIRS}
	${LIBXML2_INCLUDE_DIRS})

# The RPM libraries are statically linked as a rescanning group (they reference
# each other); librepo is static too.  Everything else (glib/gio, libcurl,
# libxml2, libcrypto, gpgme, zlib, zstd, xz, bzip2, popt, Lua, ...) is a
# normal external dependency.
target_link_libraries(rpmbootstrap PRIVATE
	"$<LINK_GROUP:RESCAN,${RPMB_RPM_LIBS},${RPMB_SOLV_LIBS}>"
	${RPMB_LIBREPO_LIB})
target_link_libraries(rpmbootstrap PRIVATE ${RPMB_EXTRA_LIBS})

# librpm 6 is C++; link the final binary with the C++ driver.
set_target_properties(rpmbootstrap PROPERTIES LINKER_LANGUAGE CXX)

add_dependencies(rpmbootstrap ${RPMB_DEPS_TARGETS})

# ---------------------------------------------------------------------------
# install (executable + shipped profiles)
# ---------------------------------------------------------------------------
include(GNUInstallDirs)
install(TARGETS rpmbootstrap RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(DIRECTORY profiles/
	DESTINATION ${CMAKE_INSTALL_DATADIR}/rpmbootstrap/profiles
	FILES_MATCHING PATTERN "*.args" PATTERN "README.md")

# ---------------------------------------------------------------------------
# unit tests (non-RPM glue)
# ---------------------------------------------------------------------------
if(RPMB_BUILD_TESTS)
	enable_testing()
	add_executable(rpmb_unit
		tests/unit.c
		src/util.c
		src/options.c
		src/profile.c
		src/pm_util.c
		src/pkg.c
		src/ns.c)
	target_include_directories(rpmb_unit PRIVATE include ${CMAKE_BINARY_DIR}/include)
	target_include_directories(rpmb_unit SYSTEM PRIVATE ${RPMB_INCLUDE_DIRS})
	target_compile_options(rpmb_unit PRIVATE -Wall -Wextra -Wshadow -Wpointer-arith)
	target_link_libraries(rpmb_unit PRIVATE ${RPMB_LIBSOLV_LIB})
	add_dependencies(rpmb_unit ${RPMB_DEPS_TARGETS})
	add_test(NAME unit COMMAND rpmb_unit)
endif()
