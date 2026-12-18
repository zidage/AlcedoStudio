#!/usr/bin/env bash
# Installs the pinned DuckDB release (library, headers, and CLI) for macOS builds into a folder.
#
# Project saves write DuckDB storage version v1.5.0, so the build needs DuckDB 1.5.0 or later.
# The Homebrew formula is not used: an older installed formula saves no project, and
# Homebrew duckdb 2.0.0 reports its commit hash as the version, so `INSTALL vss` asks the
# extension repository for a folder that does not exist.
#
# Usage: install_duckdb_macos.sh DEST_DIR
# Then configure with -DDUCKDB_INC=DEST_DIR -DDUCKDB_LIB=DEST_DIR/libduckdb.dylib and put DEST_DIR
# first in PATH, or pass --duckdb-dir DEST_DIR to package_macos.sh.
set -euo pipefail

duckdb_version="v1.5.6"
libduckdb_sha256="e0bc007d9b0094c0970ac1847a8601d10aad07cbd2910ce586ec810f77b638d6"
duckdb_cli_sha256="80a80c68736bd7dea53e8b02447e9759db0c8596ea156476ba396c44f54c5810"

if [[ $# -ne 1 ]]; then
  echo "Usage: $0 DEST_DIR" >&2
  exit 2
fi
dest_dir="$1"
mkdir -p "$dest_dir"
dest_dir="$(cd "$dest_dir" && pwd)"

if [[ -x "${dest_dir}/duckdb" && -f "${dest_dir}/libduckdb.dylib" ]] &&
   [[ "$("${dest_dir}/duckdb" --version | awk '{print $1}')" == "$duckdb_version" ]]; then
  echo "DuckDB ${duckdb_version} is already in ${dest_dir}"
  exit 0
fi

download_dir="$(mktemp -d)"
trap 'rm -rf "$download_dir"' EXIT
release_url="https://github.com/duckdb/duckdb/releases/download/${duckdb_version}"
curl -fsSL --retry 3 -o "${download_dir}/libduckdb.zip" "${release_url}/libduckdb-osx-universal.zip"
curl -fsSL --retry 3 -o "${download_dir}/duckdb_cli.zip" "${release_url}/duckdb_cli-osx-universal.zip"
echo "${libduckdb_sha256}  ${download_dir}/libduckdb.zip" | shasum -a 256 -c -
echo "${duckdb_cli_sha256}  ${download_dir}/duckdb_cli.zip" | shasum -a 256 -c -
unzip -q -o "${download_dir}/libduckdb.zip" -d "$dest_dir"
unzip -q -o "${download_dir}/duckdb_cli.zip" -d "$dest_dir"

# The release dylib has the install name @rpath/libduckdb.dylib. Give it its absolute path, as
# the Homebrew dylib has, so the build-tree executables find it without an rpath entry. The
# change invalidates the signature, so sign it again (ad hoc).
install_name_tool -id "${dest_dir}/libduckdb.dylib" "${dest_dir}/libduckdb.dylib"
codesign --force --sign - "${dest_dir}/libduckdb.dylib"
"${dest_dir}/duckdb" --version
echo "DuckDB ${duckdb_version} installed in ${dest_dir}"
