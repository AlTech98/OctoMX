#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# [audit-611] builds tests/core/profile610_main.cpp against the code of 6.10 (the tag v6.10.0), so that a profile is
# made, and the cleaned one checked, by 6.10 itself. Usage, from a checkout with toolchain/env.sh sourced:
#   tests/core/profile610.sh <build folder>        -> <build folder>/linux610/bin/profile610
# then: MX_PROFILE610_MAKER=<that program> build/linux/tests/core/tst_profile_sweep profileOf610
set -euo pipefail
here=$(cd "$(dirname "$0")/../.." && pwd)
out=${1:?build folder}
mkdir -p "$out"
out=$(cd "$out" && pwd)
src=$out/src610
if [ ! -f "$src/CMakeLists.txt" ]; then
    mkdir -p "$src"
    git -C "$here" archive v6.10.0 | tar -x -C "$src"
fi
cp "$here/tests/core/profile610_maker.h" "$here/tests/core/profile610_main.cpp" "$src/tests/core/"
grep -q profile610_main "$src/tests/core/CMakeLists.txt" || cat >> "$src/tests/core/CMakeLists.txt" <<'EOF'
add_executable(profile610 profile610_main.cpp profile610_maker.h)
target_link_libraries(profile610 PRIVATE mxcore)
EOF
cmake -S "$src" -B "$out/linux610" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo \
    -DCMAKE_CXX_FLAGS_RELWITHDEBINFO="-O2 -g1 -DNDEBUG" -DCMAKE_C_COMPILER_LAUNCHER=ccache -DCMAKE_CXX_COMPILER_LAUNCHER=ccache \
    -DCMAKE_PREFIX_PATH="$here/toolchain/qt/6.12.1/gcc_64;$here/third_party/linux" -DMX_BUILD_TESTS=ON -DMX_TEST_HOOKS=ON \
    -DMX_I2P_DIR="$here/third_party/i2pd" -DMX_LIBRATS_DIR="$here/third_party/src/librats" >/dev/null
nice ninja -C "$out/linux610" -j3 profile610
echo "$out/linux610/bin/profile610"
