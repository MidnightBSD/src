---
allowed-tools: Bash(./skills/cppcheck-clang-format-precommit/scripts/precommit_c_sanity.sh:*), Bash(git add:*), Bash(git diff:*), Bash(git status:*)
description: Format and check staged C changes before committing with the available clang-format, clang-tidy, and cppcheck tools.
---

1. Stage the C changes with `git add`.
2. Run `./skills/cppcheck-clang-format-precommit/scripts/precommit_c_sanity.sh` from the repository root.
3. Review the staged formatting and resolve reported compiler or analyzer diagnostics before committing.

The script skips each unavailable tool independently and excludes staged files under `external/`.
