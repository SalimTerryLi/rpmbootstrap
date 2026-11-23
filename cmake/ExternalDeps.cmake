# Managed third-party build for rpmbootstrap.
#
# Builds, from source, the RPM libraries this project needs and links them into
# the executable.  None of these dependencies is installed: the libraries are
# consumed directly from their build trees.
#
#   * libsolv + libsolvext        (dependency solving, RPM-MD metadata)
#   * librpm + librpmio           (package reading/verification/extraction)
#   * libpgpr                     (OpenPGP parsing/verification, built in-tree
#                                 into librpmio as rpm's legacy OpenPGP parser)
#
# The RPM series is the latest (6.0.x).  Since librpm 6 reads packages built by
# rpm 4 as well, a single build is enough.  The `rpm` binary, tools, rpmbuild,
# plugins, bindings and rpmdb backends are disabled; a patch script removes the
# build-only requirements of the components that are not built.

include(ExternalProject)

# When RPMB_DEPS_SRC_DIR is explicitly supplied it is an offline source
# directory: every archive must already exist there and remote fallback is
# disabled.  Without it, the archives are downloaded into the build tree.
set(RPMB_DEPS_SRC_DIR_GIVEN FALSE)
if(RPMB_DEPS_SRC_DIR)
	set(RPMB_DEPS_SRC_DIR_GIVEN TRUE)
endif()
if(NOT RPMB_DEPS_SRC_DIR)
	set(RPMB_DEPS_SRC_DIR "${CMAKE_BINARY_DIR}/src" CACHE PATH "Directory with downloaded source archives" FORCE)
endif()
file(MAKE_DIRECTORY "${RPMB_DEPS_SRC_DIR}")

set(RPMB_LIBSOLV_VERSION "0.7.32")
set(RPMB_RPM_VERSION "6.0.2")
set(RPMB_LIBPGPR_VERSION "1.3")
set(RPMB_LIBREPO_VERSION "1.21.2")

macro(rpmb_source_url out_var filename remote_url)
	set(rpmb_local "${RPMB_DEPS_SRC_DIR}/${filename}")
	if(RPMB_DEPS_SRC_DIR_GIVEN)
		if(NOT EXISTS "${rpmb_local}")
			message(FATAL_ERROR
				"RPMB_DEPS_SRC_DIR is set but the required source is missing: "
				"${rpmb_local}")
		endif()
		set(${out_var} "${rpmb_local}")
	elseif(EXISTS "${rpmb_local}")
		set(${out_var} "${rpmb_local}")
	else()
		set(${out_var} "${remote_url}")
	endif()
endmacro()

rpmb_source_url(RPMB_LIBSOLV_URL
	"libsolv-${RPMB_LIBSOLV_VERSION}.tar.gz"
	"https://github.com/openSUSE/libsolv/archive/refs/tags/${RPMB_LIBSOLV_VERSION}.tar.gz")
rpmb_source_url(RPMB_RPM_URL
	"rpm-${RPMB_RPM_VERSION}.tar.gz"
	"https://github.com/rpm-software-management/rpm/archive/refs/tags/rpm-${RPMB_RPM_VERSION}-release.tar.gz")
rpmb_source_url(RPMB_LIBPGPR_URL
	"libpgpr-${RPMB_LIBPGPR_VERSION}.tar.gz"
	"https://github.com/rpm-software-management/libpgpr/archive/refs/tags/${RPMB_LIBPGPR_VERSION}.tar.gz")
rpmb_source_url(RPMB_LIBREPO_URL
	"librepo-${RPMB_LIBREPO_VERSION}.tar.gz"
	"https://github.com/rpm-software-management/librepo/archive/refs/tags/${RPMB_LIBREPO_VERSION}.tar.gz")

# ---------------------------------------------------------------------------
# libsolv
# ---------------------------------------------------------------------------
ExternalProject_Add(rpmb_libsolv
	URL "${RPMB_LIBSOLV_URL}"
	DOWNLOAD_EXTRACT_TIMESTAMP TRUE
	INSTALL_COMMAND ""
	CMAKE_ARGS
		-DCMAKE_BUILD_TYPE=Release
		-DCMAKE_POSITION_INDEPENDENT_CODE=ON
		-DENABLE_STATIC=ON
		-DDISABLE_SHARED=ON
		-DWITH_LIBXML2=ON
		-DENABLE_ZLIB_COMPRESSION=${RPMB_WITH_ZLIB}
		-DENABLE_LZMA_COMPRESSION=${RPMB_WITH_LZMA}
		-DENABLE_BZIP2_COMPRESSION=${RPMB_WITH_BZIP2}
		-DENABLE_ZSTD_COMPRESSION=${RPMB_WITH_ZSTD}
		-DENABLE_RPMMD=ON
		-DENABLE_COMPS=ON
		-DENABLE_COMPLEX_DEPS=ON
	BUILD_BYPRODUCTS
		${CMAKE_BINARY_DIR}/rpmb_libsolv-prefix/src/rpmb_libsolv-build/src/libsolv.a
		${CMAKE_BINARY_DIR}/rpmb_libsolv-prefix/src/rpmb_libsolv-build/ext/libsolvext.a)

ExternalProject_Get_Property(rpmb_libsolv SOURCE_DIR)
set(RPMB_LIBSOLV_SRC "${SOURCE_DIR}")
ExternalProject_Get_Property(rpmb_libsolv BINARY_DIR)
set(RPMB_LIBSOLV_BUILD "${BINARY_DIR}")

# libsolv's public headers are consumed as <solv/...>.  Its install would lay
# them out that way; since no dependency is installed, build an equivalent
# header directory in the build tree by symlinking the public headers
# (src/ + ext/) and the generated solvversion.h.
set(RPMB_INCLUDE_SHIM "${CMAKE_BINARY_DIR}/rpmb-include")
configure_file(
	"${CMAKE_CURRENT_LIST_DIR}/libsolv_headers.cmake.in"
	"${CMAKE_BINARY_DIR}/libsolv_headers.cmake"
	@ONLY)
ExternalProject_Add_Step(rpmb_libsolv include-shim
	COMMENT "Staging libsolv public headers as <solv/...>"
	COMMAND ${CMAKE_COMMAND} -P "${CMAKE_BINARY_DIR}/libsolv_headers.cmake"
	DEPENDEES build
	ALWAYS FALSE)

# ---------------------------------------------------------------------------
# libpgpr (OpenPGP parser/verifier)
#
# libpgpr is not built standalone here: it is a source drop used by rpm's
# in-tree legacy OpenPGP backend.  This project only downloads and extracts it;
# the rpm patch step copies it into rpm's rpmio/rpmpgp_legacy/ directory.
# ---------------------------------------------------------------------------
ExternalProject_Add(rpmb_libpgpr
	URL "${RPMB_LIBPGPR_URL}"
	DOWNLOAD_EXTRACT_TIMESTAMP TRUE
	CONFIGURE_COMMAND ""
	BUILD_COMMAND ""
	INSTALL_COMMAND "")

ExternalProject_Get_Property(rpmb_libpgpr SOURCE_DIR)
set(RPMB_LIBPGPR_SRC "${SOURCE_DIR}")

# ---------------------------------------------------------------------------
# librepo (download / repomd, same RPM project)
#
# Built from source as a static archive; its external dependencies (glib/gio,
# libcurl, libxml2, libcrypto, gpgme) stay dynamic.
# ---------------------------------------------------------------------------
ExternalProject_Add(rpmb_librepo
	URL "${RPMB_LIBREPO_URL}"
	DOWNLOAD_EXTRACT_TIMESTAMP TRUE
	INSTALL_COMMAND ""
	CMAKE_ARGS
		-DCMAKE_BUILD_TYPE=Release
		-DCMAKE_POSITION_INDEPENDENT_CODE=ON
		-DENABLE_STATIC=ON
		-DENABLE_TESTS=OFF
		-DENABLE_DOCS=OFF
		-DENABLE_EXAMPLES=OFF
		-DENABLE_PYTHON=OFF
		-DWITH_ZCHUNK=OFF
		-DUSE_GPGME=ON
		-DENABLE_SELINUX=OFF
	BUILD_COMMAND ${CMAKE_COMMAND} --build <BINARY_DIR> --target librepo-static
	BUILD_BYPRODUCTS
		${CMAKE_BINARY_DIR}/rpmb_librepo-prefix/src/rpmb_librepo-build/librepo/librepo.a)

ExternalProject_Get_Property(rpmb_librepo SOURCE_DIR)
set(RPMB_LIBREPO_SRC "${SOURCE_DIR}")
ExternalProject_Get_Property(rpmb_librepo BINARY_DIR)
set(RPMB_LIBREPO_BUILD "${BINARY_DIR}")
set(RPMB_LIBREPO_LIB "${RPMB_LIBREPO_BUILD}/librepo/librepo.a")
# Public headers live in the source tree (<librepo/librepo.h>); generated
# headers such as handle.h live in the build tree and are included both as
# <librepo/handle.h> and "handle.h".
set(RPMB_LIBREPO_INCLUDE_DIRS "${RPMB_LIBREPO_SRC}" "${RPMB_LIBREPO_BUILD}" "${RPMB_LIBREPO_BUILD}/librepo")

# ---------------------------------------------------------------------------
# rpm 6
# ---------------------------------------------------------------------------

# Crypto mode: "openssl" (default) provides OpenPGP via libpgpr and digests via
# OpenSSL.  "none" disables OpenPGP (rpm dummy backend) and serves digests from
# the libsolv-backed shim.  librepo needs libcrypto either way.
if(RPMB_CRYPTO STREQUAL "none")
	set(RPMB_DIGEST_SHIM "${CMAKE_CURRENT_LIST_DIR}/../third_party/shims/digest_libsolv.c")
	set(RPMB_RPM_WITH_OPENSSL OFF)
	set(RPMB_RPM_LEGACY_OPENPGP OFF)
else()
	set(RPMB_DIGEST_SHIM "")
	set(RPMB_RPM_WITH_OPENSSL ON)
	set(RPMB_RPM_LEGACY_OPENPGP ON)
endif()

ExternalProject_Add(rpmb_rpm
	URL "${RPMB_RPM_URL}"
	DOWNLOAD_EXTRACT_TIMESTAMP TRUE
	PATCH_COMMAND sh ${CMAKE_CURRENT_LIST_DIR}/../third_party/patches/patch-rpm.sh <SOURCE_DIR> ${RPMB_LIBPGPR_SRC} "${RPMB_DIGEST_SHIM}" "${RPMB_INCLUDE_SHIM}"
	INSTALL_COMMAND ""
	CMAKE_ARGS
		-DCMAKE_BUILD_TYPE=Release
		-DCMAKE_POSITION_INDEPENDENT_CODE=ON
		-DCMAKE_CXX_STANDARD=17
		-DWITH_OPENSSL=${RPMB_RPM_WITH_OPENSSL}
		-DWITH_BZIP2=${RPMB_WITH_BZIP2}
		-DWITH_ZSTD=${RPMB_WITH_ZSTD}
		-DWITH_LIBLZMA=${RPMB_WITH_LZMA}
		-DWITH_SEQUOIA=OFF
		-DWITH_LEGACY_OPENPGP=${RPMB_RPM_LEGACY_OPENPGP}
		-DWITH_CAP=OFF
		-DWITH_ACL=OFF
		-DWITH_SELINUX=OFF
		-DWITH_DBUS=OFF
		-DWITH_AUDIT=OFF
		-DWITH_FAPOLICYD=OFF
		-DWITH_FSVERITY=OFF
		-DWITH_IMAEVM=OFF
		-DWITH_READLINE=OFF
		-DWITH_LIBDW=OFF
		-DWITH_LIBELF=OFF
		-DENABLE_SQLITE=OFF
		-DENABLE_NDB=OFF
		-DENABLE_BDB_RO=OFF
		-DENABLE_PLUGINS=OFF
		-DENABLE_PYTHON=OFF
		-DENABLE_TESTSUITE=OFF
		-DENABLE_NLS=OFF
		-DENABLE_OPENMP=OFF
	BUILD_COMMAND ${CMAKE_COMMAND} --build <BINARY_DIR> --target librpm librpmio
	BUILD_BYPRODUCTS
		${CMAKE_BINARY_DIR}/rpmb_rpm-prefix/src/rpmb_rpm-build/lib/liblibrpm.a
		${CMAKE_BINARY_DIR}/rpmb_rpm-prefix/src/rpmb_rpm-build/rpmio/liblibrpmio.a)

# libpgpr must be downloaded and extracted before rpm's patch step runs.
ExternalProject_Add_StepDependencies(rpmb_rpm patch rpmb_libpgpr)

# The crypto-free digest shim compiles against <solv/...>, so rpm must be
# configured after libsolv (and its staged headers) are ready.
if(RPMB_CRYPTO STREQUAL "none")
	ExternalProject_Add_StepDependencies(rpmb_rpm configure rpmb_libsolv)
endif()

ExternalProject_Get_Property(rpmb_rpm SOURCE_DIR)
set(RPMB_RPM_SRC "${SOURCE_DIR}")
ExternalProject_Get_Property(rpmb_rpm BINARY_DIR)
set(RPMB_RPM_BUILD "${BINARY_DIR}")

# ---------------------------------------------------------------------------
# exported variables
# ---------------------------------------------------------------------------
set(RPMB_INCLUDE_DIRS
	"${RPMB_INCLUDE_SHIM}"
	"${RPMB_RPM_SRC}/include"
	${RPMB_LIBREPO_INCLUDE_DIRS})
set(RPMB_SOLV_LIBS
	"${RPMB_LIBSOLV_BUILD}/ext/libsolvext.a"
	"${RPMB_LIBSOLV_BUILD}/src/libsolv.a")
set(RPMB_LIBSOLV_LIB "${RPMB_LIBSOLV_BUILD}/src/libsolv.a")
set(RPMB_RPM_LIBS
	"${RPMB_RPM_BUILD}/lib/liblibrpm.a"
	"${RPMB_RPM_BUILD}/rpmio/liblibrpmio.a")
set(RPMB_DEPS_TARGETS rpmb_libsolv rpmb_rpm rpmb_librepo)
