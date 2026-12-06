#!/usr/bin/env sh
# Builds and runs the FGSBass host tests. Takes a couple of seconds and needs
# nothing but a C++17 compiler; it never touches Gradle, the NDK or the APK.
set -eu

here="$(cd "$(dirname "$0")" && pwd)"
module="$here/../../app/src/main/cpp/libjamesdsp-wrapper/fgsbass"
build="${TMPDIR:-/tmp}/fgsbass-tests"

"${CXX:-c++}" -std=c++17 -O2 -ffp-contract=off -Wall -Wextra \
    -I "$module" \
    -o "$build" "$here/fgsbass_tests.cpp" "$module/FgsBassProcessor.cpp"

"$build"
