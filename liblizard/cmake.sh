# CMake 3.22 or later, for every build script that runs CMake (sourced, POSIX sh: liblizard/build.sh, lizard-android/build.sh),
# the caller naming liblizard's folder in LIZ_LIB: the PATH's where it is one, else fetched with pip into
# liblizard/.tools/cmake and put first on the PATH (no root; a build image with Python and no CMake, as Cloudflare
# Pages' are, builds unattended).
liz_cmake_dir="$(cd "${LIZ_LIB:?LIZ_LIB names liblizard}" && pwd)/.tools/cmake"
liz_cmake_v=
command -v cmake >/dev/null 2>&1 && liz_cmake_v=$(cmake --version | sed -n 's/^cmake version \([0-9]*\)\.\([0-9]*\).*/\1 \2/p')
if [ -z "$liz_cmake_v" ] || [ "$(echo "$liz_cmake_v" | awk '{ print ($1 > 3 || ($1 == 3 && $2 >= 22)) }')" != 1 ]; then
  [ -x "$liz_cmake_dir/cmake/data/bin/cmake" ] || python3 -m pip install -q --target "$liz_cmake_dir" "cmake>=3.22"
  PATH="$liz_cmake_dir/cmake/data/bin:$PATH"; export PATH
fi
unset liz_cmake_dir liz_cmake_v
