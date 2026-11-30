#!/usr/bin/env bash
set -euo pipefail

repo_root="$(git rev-parse --show-toplevel)"
cd "$repo_root"

pick_clang_tool() {
  local tool="$1"
  local candidate version best=""
  local best_version=-1
  local version_pattern="^${tool}-?([0-9]+)$"

  for candidate in "${tool}19" "$tool"; do
    if command -v "$candidate" >/dev/null 2>&1; then
      printf '%s\n' "$candidate"
      return 0
    fi
  done

  while IFS= read -r candidate; do
    if [[ "$candidate" =~ $version_pattern ]]; then
      version=$((10#${BASH_REMATCH[1]}))
      if ((version > best_version)); then
        best_version=$version
        best="$candidate"
      fi
    fi
  done < <(compgen -c "$tool")
  printf '%s\n' "$best"
}

run_check() {
  local tool="$1"
  shift
  local log="$log_dir/$tool.log"
  local status=0
  local diagnostic='(^|: )(fatal error|error|warning):'

  printf 'Running %s on staged files...\n' "$tool"
  "$@" >"$log" 2>&1 || status=$?
  if grep -E "$diagnostic" "$log"; then
    return 1
  fi
  if ((status != 0)); then
    cat "$log"
    printf '%s exited with status %d.\n' "$tool" "$status"
    return 1
  fi
  printf '%s: clean (no errors or warnings).\n' "$tool"
}

pathspec=(':(glob)**/*.c' ':(glob)**/*.h' ':(exclude,glob)external/**')
mapfile -d '' -t staged_files < <(git diff --cached --name-only -z --diff-filter=ACMR -- "${pathspec[@]}")
if ((${#staged_files[@]} == 0)); then
  echo "No staged C sources or headers."
  exit 0
fi

staged_c_files=()
for file in "${staged_files[@]}"; do
  if [[ "$file" == *.c ]]; then
    staged_c_files+=("$file")
  fi
done

result=0
clang_format_bin="$(pick_clang_tool clang-format)"
if [[ -n "$clang_format_bin" ]]; then
  printf 'Formatting staged files with %s...\n' "$clang_format_bin"
  if "$clang_format_bin" -i "${staged_files[@]}"; then
    git add -- "${staged_files[@]}"
  else
    result=1
  fi
else
  echo "clang-format unavailable. Skipping formatting."
fi

include_dirs=(-I. -Ilibmport -Ilibexec -Iexternal/tllist -Iexternal/lua/src
  -I/usr/include/private/ucl -I/usr/include/ucl -I/usr/include/private/zstd -I/usr/local/include)
log_dir="$(mktemp -d "${TMPDIR:-/tmp}/mport-c-sanity.XXXXXX")"
trap 'rm -f "$log_dir/clang-tidy.log" "$log_dir/cppcheck.log"; rmdir "$log_dir"' EXIT

clang_tidy_bin="$(pick_clang_tool clang-tidy)"
if ((${#staged_c_files[@]} == 0)); then
  echo "No staged C sources. Skipping clang-tidy."
elif [[ -n "$clang_tidy_bin" ]]; then
  run_check clang-tidy "$clang_tidy_bin" \
    -checks='clang-analyzer-*,bugprone-*,cert-*,security-*,-cert-err34-c' \
    -warnings-as-errors='clang-analyzer-*,cert-*,security-*' \
    -quiet "${staged_c_files[@]}" -- -std=gnu99 "${include_dirs[@]}" || result=1
else
  echo "clang-tidy unavailable. Skipping clang-tidy."
fi

if command -v cppcheck >/dev/null 2>&1; then
  run_check cppcheck cppcheck \
    --std=c11 --enable=warning,style,performance,portability \
    --inconclusive --force --inline-suppr --suppress=missingIncludeSystem \
    "${include_dirs[@]}" "${staged_files[@]}" || result=1
else
  echo "cppcheck unavailable. Skipping cppcheck."
fi
exit "$result"
