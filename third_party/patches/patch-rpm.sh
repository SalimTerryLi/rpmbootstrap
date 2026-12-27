#!/bin/sh
# Patch an RPM 6 source tree for a minimal, static, library-only build.
#
# Usage: patch-rpm.sh SOURCE_DIR LIBPGPR_SRC_DIR [DIGEST_SHIM SOLV_INCLUDE_DIR]
#
# LIBPGPR_SRC_DIR is an unpacked libpgpr tree; unless a crypto-free digest shim
# is requested, its sources are dropped into rpmio/rpmpgp_legacy/ so rpm builds
# its in-tree legacy OpenPGP backend (-DWITH_LEGACY_OPENPGP=ON) instead of the
# Rust rpm-sequoia backend.
#
# If DIGEST_SHIM is non-empty (crypto-free build, -DRPMB_CRYPTO=none) the
# OpenPGP backend is skipped entirely and rpm's digest layer is backed by the
# given shim (which uses libsolv's bundled hashes), so neither OpenSSL nor
# libgcrypt is needed.
set -eu

D="$1"
LIBPGPR="$2"
DIGEST_SHIM="${3:-}"
SOLV_INCDIR="${4:-}"

# Build static libraries instead of shared ones.
sed -i 's/add_library(librpm SHARED)/add_library(librpm STATIC)/' "$D/lib/CMakeLists.txt"
sed -i 's/add_library(librpmio SHARED)/add_library(librpmio STATIC)/' "$D/rpmio/CMakeLists.txt"

# We do not build documentation or the rpmbuild tools, so its build-only
# requirements (scdoc, libmagic) must not be mandatory.
sed -i 's/find_library(MAGIC_LIBRARY NAMES magic REQUIRED)/find_library(MAGIC_LIBRARY NAMES magic)/' "$D/CMakeLists.txt"
sed -i 's/find_path(MAGIC_INCLUDE_DIR NAMES magic.h REQUIRED)/find_path(MAGIC_INCLUDE_DIR NAMES magic.h)/' "$D/CMakeLists.txt"
sed -i 's/find_program(SCDOC NAMES scdoc REQUIRED)/find_program(SCDOC NAMES scdoc)/' "$D/CMakeLists.txt"

# libarchive is only used by rpm2archive/rpmuncompress, which live in tools/
# (removed below).  Drop the build-only requirement; if a future rpm starts
# using libarchive from the libraries this project builds, the build will fail.
sed -i '/pkg_check_modules(LIBARCHIVE REQUIRED IMPORTED_TARGET libarchive)/d' "$D/CMakeLists.txt"

# Upstream adds -fhardened when available.  If the caller's build flags already
# define _FORTIFY_SOURCE (common in packaging builds), GCC warns that
# -fhardened cannot enable it.  Silence that warning without dropping any
# hardening options.
sed -i '/^add_subdirectory(include\/rpm)/i\
check_c_compiler_flag(-Wno-hardened rpmb_has_wno_hardened)\
if(rpmb_has_wno_hardened)\
    add_compile_options(-Wno-hardened)\
endif()
' "$D/CMakeLists.txt"

# Only build the parts this project needs: include/, misc/, rpmio/, lib/.
for d in docs build sign tools fileattrs scripts plugins python tests po; do
	sed -i "/add_subdirectory($d)/d" "$D/CMakeLists.txt"
done

# We do not install rpm or consume its CMake package export (the static
# libraries and headers are copied out directly).  Drop the export set: it
# would otherwise reject the in-tree rpmpgp_legacy object library that
# librpmio depends on.
sed -i '/^export(TARGETS librpm/,/^)/d' "$D/CMakeLists.txt"
sed -i '/^install(EXPORT rpm-targets/,/^)/d' "$D/CMakeLists.txt"

if [ -n "$DIGEST_SHIM" ]; then
	# Crypto-free: no OpenPGP backend, digest via the libsolv-backed shim.
	cp "$DIGEST_SHIM" "$D/rpmio/digest_libsolv.c"
	# Drop OpenSSL/libgcrypt from the digest selection, leaving the (now empty)
	# if/else, then add the shim.
	sed -i \
		-e '/find_package(OpenSSL/d' \
		-e '/digest_openssl.cc/d' \
		-e '/OpenSSL::Crypto/d' \
		-e '/pkg_check_modules(LIBGCRYPT/d' \
		-e '/digest_libgcrypt.cc/d' \
		-e '/LIBGCRYPT/d' \
		"$D/rpmio/CMakeLists.txt"
	{
		printf '\n# rpmbootstrap: crypto-free digest backend (libsolv hashes)\n'
		printf 'target_sources(librpmio PRIVATE digest_libsolv.c)\n'
		printf 'target_include_directories(librpmio PRIVATE "%s")\n' "$SOLV_INCDIR"
	} >> "$D/rpmio/CMakeLists.txt"
else
	# Install libpgpr as rpm's in-tree legacy OpenPGP backend.
	PGPRD="$D/rpmio/rpmpgp_legacy"
	rm -rf "$PGPRD"
	mkdir -p "$PGPRD"
	cp "$LIBPGPR"/*.c "$LIBPGPR"/*.h "$PGPRD"/
	cp "$LIBPGPR/CMakeLists-rpm.txt" "$PGPRD/CMakeLists.txt"
fi
