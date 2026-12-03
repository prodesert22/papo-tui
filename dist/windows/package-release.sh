#!/usr/bin/bash
# The Windows release packages: ZIP, installer and their installation lifecycle. tools/ci.py exec
# runs it in the toolchain's shell, which sets PAPO_BUILD and PAPO_PREFIX; CI sets BUILD_ARCH and
# either RELEASE_VERSION, which the Release workflow checked, or RELEASE_REF, a tag to check here.
set -eu
ISCC="$(python dist/windows/tools.py | tail -1)"
export ISCC
version="${RELEASE_VERSION:-}"
if [ -z "$version" ]; then
    version="$(python dist/release.py "$RELEASE_REF" --require-head)"
fi
python dist/package.py --build "$PAPO_BUILD/release" --output build/artifacts --formats zip,installer \
    --arch "$BUILD_ARCH" --flavor windows --dependency-prefix "$PAPO_PREFIX"
python dist/windows/verify.py --artifacts build/artifacts --version "$version" --arch "$BUILD_ARCH"
