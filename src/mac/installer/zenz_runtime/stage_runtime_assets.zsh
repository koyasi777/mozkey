#!/bin/zsh

set -eu
setopt pipe_fail

export PATH="/usr/bin:/bin:/usr/sbin:/sbin:/opt/homebrew/bin:${PATH:-}"

EXPECTED_FORMAT="mozkey-macos-zenz-runtime-v1"

EXPECTED_LLAMA_REPOSITORY="https://github.com/ggml-org/llama.cpp.git"
EXPECTED_LLAMA_TAG="v0.7.0"
EXPECTED_LLAMA_COMMIT="620d2225cc436ab0b001e3200e590e3b286ef9ab"
EXPECTED_PATCH_SHA256="6db5c11b2da8415d6b37200ec6aa4f3fdcdde8efb1e7a71375fe331a7b0e829a"
EXPECTED_PATCHED_SOURCE_SHA256="3a65249edbcaf4a21742e44f89a2be810a75e53c892bb5905e1a5dc71227184d"
EXPECTED_DUAL_LIVENESS_PATCH_SHA256="3267e978f61456c32dfb83b15bf0f3a75393c5f98c946ee7a2846f7121b36dda"
EXPECTED_PATCHED_LLAMA_MAIN_SHA256="2197ffc83775b865b97b35528a99f1daa692cf25eb4e952509e46e2cfebbf976"

EXPECTED_MODEL_REPOSITORY="Miwa-Keita/nagamochi-v1-stage2-gguf"
EXPECTED_MODEL_REVISION="f8c94fb3efe4915b21dddf8bdeafd3a27682d8d4"
EXPECTED_MODEL_REMOTE_FILE="model-Q5_K_M.gguf"
EXPECTED_MODEL_OUTPUT_FILE="nagamochi-v1-stage2-Q5_K_M.gguf"
EXPECTED_MODEL_SHA256="bac5d6a0e9dd3a110c51b242eb9239f278e1bf8a5747a8611de8b0af9743c05c"

EXPECTED_MINIMUM_MACOS="12.0"
EXPECTED_ARCHITECTURES="x86_64,arm64"

die() {
  print -u2 -- "ERROR: $*"
  exit 1
}

sha256_file() {
  /usr/bin/shasum -a 256 "$1" |
    /usr/bin/awk '{print $1}'
}

contract_value() {
  local contract="$1"
  local key="$2"

  local count
  count="$(
    /usr/bin/awk \
      -F= \
      -v key="$key" \
      '$1 == key {count++} END {print count + 0}' \
      "$contract"
  )"

  [[ "$count" == "1" ]] ||
    die "BUILD-CONTRACT key must appear exactly once: $key"

  /usr/bin/awk \
    -F= \
    -v key="$key" \
    '$1 == key {
      print substr($0, index($0, "=") + 1)
      exit
    }' \
    "$contract"
}

extract_minos() {
  /usr/bin/otool -l "$1" |
    /usr/bin/awk '
      /LC_BUILD_VERSION/ {
        found = 1
        next
      }

      found && $1 == "minos" {
        print $2
        found = 0
      }
    '
}

check_system_only() {
  local binary="$1"
  local unexpected

  unexpected="$(
    /usr/bin/otool -L "$binary" |
      /usr/bin/awk 'NR > 1 && $1 !~ /^\/(System\/Library|usr\/lib)\// {print $1}'
  )" || die "Cannot inspect dynamic libraries: $binary"

  [[ -z "$unexpected" ]] || {
    print -u2 -- "Unexpected non-system dynamic libraries in $binary:"
    print -u2 -- "$unexpected"
    return 1
  }
}

check_tokenizer_marker() {
  /usr/bin/strings "$1" |
    /usr/bin/grep -F \
      'gpt2-small-japanese-char' \
      >/dev/null
}

# mozc_zenz_guard always passes this switch, so a worker without it exits
# immediately and the scorer can never become ready.
check_dual_liveness_marker() {
  /usr/bin/strings "$1" |
    /usr/bin/grep -F -- \
      '--mozkey-zenz-dual-liveness-v1' \
      >/dev/null
}

script_path="${0:A}"
script_dir="${script_path:h}"
builder="$script_dir/build_universal_runtime.zsh"

source_root="${1:-${MOZKEY_ZENZ_RUNTIME_SOURCE:-}}"

check_staged=0
if (( $# == 1 )) && [[ "$1" == "--check-staged" ]]; then
  source_root="$script_dir"
  check_staged=1
elif (( $# > 1 )) || [[ -z "$source_root" || "$source_root" == --* ]]; then
  print -u2 -- "Usage:"
  print -u2 -- "  $0 /path/to/formal-runtime-output"
  print -u2 -- "  $0 --check-staged"
  print -u2 -- ""
  print -u2 -- "Alternatively set MOZKEY_ZENZ_RUNTIME_SOURCE."
  exit 2
fi

source_root="${source_root:A}"

source_llama="$source_root/llama-server"
source_model="$source_root/models/$EXPECTED_MODEL_OUTPUT_FILE"
source_contract="$source_root/BUILD-CONTRACT.txt"

destination_llama="$script_dir/llama-server"
destination_model="$script_dir/models/$EXPECTED_MODEL_OUTPUT_FILE"
destination_contract="$script_dir/BUILD-CONTRACT.txt"

for required_file in \
  "$builder" \
  "$source_llama" \
  "$source_model" \
  "$source_contract"; do

  [[ -f "$required_file" ]] ||
    die "Required file missing: $required_file"
done

echo "===== VERIFY FORMAL BUILD CONTRACT ====="

format="$(contract_value "$source_contract" format)"
builder_sha="$(contract_value "$source_contract" builder_script_sha256)"
llama_repository="$(contract_value "$source_contract" llama_cpp_repository)"
llama_tag="$(contract_value "$source_contract" llama_cpp_tag)"
llama_commit="$(contract_value "$source_contract" llama_cpp_commit)"
patch_sha="$(contract_value "$source_contract" zenz_patch_sha256)"
patched_source_sha="$(
  contract_value "$source_contract" patched_llama_vocab_sha256
)"
dual_liveness_patch_sha="$(
  contract_value "$source_contract" mozkey_dual_liveness_patch_sha256
)"
patched_llama_main_sha="$(
  contract_value "$source_contract" patched_llama_server_main_sha256
)"
model_repository="$(contract_value "$source_contract" model_repository)"
model_revision="$(contract_value "$source_contract" model_revision)"
model_remote_file="$(contract_value "$source_contract" model_remote_file)"
model_output_file="$(contract_value "$source_contract" model_output_file)"
contract_model_sha="$(contract_value "$source_contract" model_sha256)"
minimum_macos="$(contract_value "$source_contract" minimum_macos)"
architectures="$(contract_value "$source_contract" architectures)"
arm_sha="$(contract_value "$source_contract" arm64_thin_sha256)"
x86_sha="$(contract_value "$source_contract" x86_64_thin_sha256)"
universal_sha="$(
  contract_value "$source_contract" universal_unsigned_sha256
)"
signing="$(contract_value "$source_contract" signing)"

[[ "$format" == "$EXPECTED_FORMAT" ]] ||
  die "Unexpected BUILD-CONTRACT format"

[[ "$builder_sha" == "$(sha256_file "$builder")" ]] ||
  die "Runtime was not built by the current tracked builder script"

[[ "$llama_repository" == "$EXPECTED_LLAMA_REPOSITORY" ]] ||
  die "Unexpected llama.cpp repository"

[[ "$llama_tag" == "$EXPECTED_LLAMA_TAG" ]] ||
  die "Unexpected llama.cpp tag"

[[ "$llama_commit" == "$EXPECTED_LLAMA_COMMIT" ]] ||
  die "Unexpected llama.cpp commit"

[[ "$patch_sha" == "$EXPECTED_PATCH_SHA256" ]] ||
  die "Unexpected tokenizer patch identity"

[[ "$patched_source_sha" == "$EXPECTED_PATCHED_SOURCE_SHA256" ]] ||
  die "Unexpected patched llama-vocab.cpp identity"

[[ "$dual_liveness_patch_sha" == "$EXPECTED_DUAL_LIVENESS_PATCH_SHA256" ]] ||
  die "Unexpected dual-liveness patch identity"

[[ "$patched_llama_main_sha" == "$EXPECTED_PATCHED_LLAMA_MAIN_SHA256" ]] ||
  die "Unexpected patched llama-server main.cpp identity"

[[ "$model_repository" == "$EXPECTED_MODEL_REPOSITORY" ]] ||
  die "Unexpected model repository"

[[ "$model_revision" == "$EXPECTED_MODEL_REVISION" ]] ||
  die "Unexpected model revision"

[[ "$model_remote_file" == "$EXPECTED_MODEL_REMOTE_FILE" ]] ||
  die "Unexpected model source filename"

[[ "$model_output_file" == "$EXPECTED_MODEL_OUTPUT_FILE" ]] ||
  die "Unexpected model output filename"

[[ "$contract_model_sha" == "$EXPECTED_MODEL_SHA256" ]] ||
  die "Unexpected model SHA in BUILD-CONTRACT"

[[ "$minimum_macos" == "$EXPECTED_MINIMUM_MACOS" ]] ||
  die "Unexpected minimum macOS contract"

[[ "$architectures" == "$EXPECTED_ARCHITECTURES" ]] ||
  die "Unexpected architecture contract"

[[ "$signing" == "downstream_after_lipo" ]] ||
  die "Unexpected signing contract"

echo "Format             = $format"
echo "Builder SHA256     = $builder_sha"
echo "llama.cpp commit   = $llama_commit"
echo "Patch SHA256       = $patch_sha"
echo "Model revision     = $model_revision"
echo "arm64 thin SHA256  = $arm_sha"
echo "x86_64 thin SHA256 = $x86_sha"
echo "Universal SHA256   = $universal_sha"

echo
echo "===== VERIFY SOURCE UNIVERSAL RUNTIME ====="

actual_universal_sha="$(sha256_file "$source_llama")"
actual_model_sha="$(sha256_file "$source_model")"

[[ "$actual_universal_sha" == "$universal_sha" ]] ||
  die "Universal binary does not match BUILD-CONTRACT"

[[ "$actual_model_sha" == "$EXPECTED_MODEL_SHA256" ]] ||
  die "Model SHA-256 mismatch"

archs="$(/usr/bin/lipo -archs "$source_llama")"

print -- "$archs" |
  /usr/bin/grep -qw arm64 ||
  die "Universal runtime has no arm64 slice"

print -- "$archs" |
  /usr/bin/grep -qw x86_64 ||
  die "Universal runtime has no x86_64 slice"

tmp_dir="$(
  /usr/bin/mktemp -d \
    "${TMPDIR:-/tmp}/mozkey-stage-runtime.XXXXXX"
)"

cleanup() {
  /bin/rm -rf "$tmp_dir"
}

trap cleanup EXIT

arm="$tmp_dir/llama-server.arm64"
x86="$tmp_dir/llama-server.x86_64"

/usr/bin/lipo \
  "$source_llama" \
  -thin arm64 \
  -output "$arm"

/usr/bin/lipo \
  "$source_llama" \
  -thin x86_64 \
  -output "$x86"

[[ "$(sha256_file "$arm")" == "$arm_sha" ]] ||
  die "arm64 slice does not match BUILD-CONTRACT"

[[ "$(sha256_file "$x86")" == "$x86_sha" ]] ||
  die "x86_64 slice does not match BUILD-CONTRACT"

for thin in "$arm" "$x86"; do
  [[ "$(extract_minos "$thin")" == "$EXPECTED_MINIMUM_MACOS" ]] ||
    die "Runtime slice deployment target mismatch: $thin"

  check_system_only "$thin" ||
    die "Runtime slice dynamic-library contract failed: $thin"

  check_tokenizer_marker "$thin" ||
    die "Runtime slice tokenizer marker missing: $thin"

  check_dual_liveness_marker "$thin" ||
    die "Runtime slice dual-liveness marker missing: $thin"
done

echo "Source runtime identity = EXACT"
echo "Source model identity   = EXACT"
echo "Source runtime structure = PASS"

if (( ! check_staged )); then
  echo
  echo "===== STAGE FORMAL RUNTIME ASSETS ====="

  /bin/mkdir -p "$script_dir/models"

  /usr/bin/install \
    -m 0755 \
    "$source_llama" \
    "$destination_llama"

  /usr/bin/install \
    -m 0644 \
    "$source_model" \
    "$destination_model"

  /usr/bin/install \
    -m 0644 \
    "$source_contract" \
    "$destination_contract"

  /usr/bin/xattr -c "$destination_llama" 2>/dev/null || true
  /usr/bin/xattr -c "$destination_model" 2>/dev/null || true
  /usr/bin/xattr -c "$destination_contract" 2>/dev/null || true

  echo
  echo "===== VERIFY STAGED IDENTITIES ====="

  [[ "$(sha256_file "$destination_llama")" == "$universal_sha" ]] ||
    die "Staged Universal binary mismatch"

  [[ "$(sha256_file "$destination_model")" == "$EXPECTED_MODEL_SHA256" ]] ||
    die "Staged model mismatch"

  [[ "$(sha256_file "$destination_contract")" == "$(sha256_file "$source_contract")" ]] ||
    die "Staged BUILD-CONTRACT mismatch"
fi

repo_root="$(
  /usr/bin/git \
    -C "$script_dir" \
    rev-parse \
    --show-toplevel \
    2>/dev/null ||
    true
)"

if [[ -n "$repo_root" ]]; then
  for destination in \
    "$destination_llama" \
    "$destination_model" \
    "$destination_contract"; do

    relative="${destination#$repo_root/}"

    /usr/bin/git \
      -C "$repo_root" \
      check-ignore \
      -q \
      "$relative" ||
      die "Staged runtime file is not ignored by Git: $relative"
  done
fi

echo "Git ignore contract = PASS"

echo
echo "===== RESULT ====="
echo "Source root            = $source_root"
echo "llama.cpp commit       = $llama_commit"
echo "Builder SHA256         = $builder_sha"
echo "Universal SHA256       = $universal_sha"
echo "arm64 thin SHA256      = $arm_sha"
echo "x86_64 thin SHA256     = $x86_sha"
echo "Model SHA256           = $actual_model_sha"
echo "Architectures          = arm64 + x86_64"
echo "Minimum macOS          = $EXPECTED_MINIMUM_MACOS"
echo "Dynamic libraries      = SYSTEM ONLY"
echo "Tokenizer marker       = PRESENT BOTH SLICES"
echo "Dual-liveness marker   = PRESENT BOTH SLICES"
if (( check_staged )); then
  echo "MOZKEY_NAGAMOCHI_MAC_ASSETS=PASS Mode=CHECK_STAGED"
else
  echo "BUILD-CONTRACT staged  = YES"
  echo "Formal macOS nagamochi Universal runtime assets staged successfully."
fi
