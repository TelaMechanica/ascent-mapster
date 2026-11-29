#!/bin/sh
# Regenerates SHA256_MANIFEST.txt over everything shipped.
# Excludes generated build output and the manifest itself.
set -eu
cd "$(dirname "$0")"
# Preserve all existing build output; the find exclusions below omit it.
{
  echo "# SHA256_MANIFEST.txt"
  echo "# Ascent moving-map Phase 2 — flicker hardening + tile paging, 2026-09-16"
  echo "#"
  echo "# Verify with:   sha256sum -c SHA256_MANIFEST.txt"
  echo "# Regenerate with: ./make_manifest.sh"
  echo "#"
  echo "# Covers every file in the package except this manifest and generated"
  echo "# build output (build/host/)."
  echo "#"
} > SHA256_MANIFEST.txt
find . -type f \
     ! -name SHA256_MANIFEST.txt \
     ! -path './build/host/*' \
     ! -name '*.o' \
  | sed 's|^\./||' | LC_ALL=C sort \
  | xargs sha256sum >> SHA256_MANIFEST.txt
echo "$(grep -vc '^#' SHA256_MANIFEST.txt) files hashed"
