#!/bin/bash
# Build from the locked source tarball in a fresh directory, outside any checkout.
# Usage: bash build_linux_llama.sh llama.tar.gz NEW_DIRECTORY [--avx2]
set -euo pipefail
[[ $# == 2 || ( $# == 3 && $3 == --avx2 ) ]]
[[ $(uname -sm) == 'Linux x86_64' ]]
src=$(realpath -e "$(dirname "$0")/../../src")
archive=$(realpath -e "$1")
out=$(realpath -m "$2")
mkdir -m700 -- "$out"
cd "$out"
if git rev-parse --is-inside-work-tree >/dev/null 2>&1; then
  echo "Use a new build directory outside the repository" >&2
  exit 2
fi
# Extract exactly the bytes checked here, even if the original is replaced.
cp -- "$archive" source.tgz
echo "1d4a987d9bd048f6e93107e838026438df70fbde237fc0c69c63d600512b4bd9  source.tgz" | sha256sum -c -
tar -xzf source.tgz --strip-components=1
[[ $(git hash-object tools/server/main.cpp) == 7f17c56a8c2989ba4071a50aa7828cfdcb50a08b ]]
git apply "$src/mac/installer/zenz_runtime/patches/llama-vocab-gpt2-small-japanese-char.patch"
git apply "$src/mac/installer/zenz_runtime/patches/llama-server-mozkey-dual-liveness.patch"
git apply --unidiff-zero "$src/unix/zenz_runtime/patches/llama-server-mozkey-linux-dual-liveness.patch"
export LC_ALL=C TZ=UTC SOURCE_DATE_EPOCH=1798416000
export CFLAGS="-ffile-prefix-map=$out=/usr/src/mozkey/llama.cpp"
export CXXFLAGS="$CFLAGS"
# Build independent static CPU backends. Neither server loads plugins.
build() {
  local profile=$1 vector=$2 name=$3
  cmake -S . -B "$profile" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DBUILD_SHARED_LIBS=OFF -DGGML_NATIVE=OFF -DGGML_OPENMP=OFF \
    -DGGML_BACKEND_DL=OFF -DGGML_CCACHE=OFF -DGGML_SSE42="$vector" \
    -DGGML_AVX="$vector" -DGGML_AVX2="$vector" -DGGML_FMA="$vector" \
    -DGGML_F16C="$vector" -DLLAMA_BUILD_TESTS=OFF -DLLAMA_BUILD_EXAMPLES=OFF \
    -DLLAMA_OPENSSL=OFF -DLLAMA_BUILD_UI=OFF -DLLAMA_USE_PREBUILT_UI=OFF \
    -DLLAMA_BUILD_SERVER=ON -DFETCHCONTENT_FULLY_DISCONNECTED=ON
  cmake --build "$profile" -j "${LLAMA_JOBS:-2}" --target llama-server
  install -m755 "$profile/bin/llama-server" "$name"
  sha256sum "$name"
}
build build OFF llama-server
if [[ ${3:-} == --avx2 ]]; then
  build build-avx2 ON llama-server-avx2
fi
