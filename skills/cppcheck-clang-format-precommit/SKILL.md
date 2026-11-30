---
name: cppcheck-clang-format-precommit
description: Format and check staged C changes before committing with the available clang-format, clang-tidy, and cppcheck tools.
---

# C pre-commit sanity

1. Stage the C changes.
2. Run `./skills/cppcheck-clang-format-precommit/scripts/precommit_c_sanity.sh` from the repository root.
3. Review the staged formatting and resolve any reported compiler or analyzer diagnostics before committing.

The script skips each unavailable tool independently and excludes staged files under `external/`. Clang-format formats and restages C sources and headers. Clang-tidy analyzes C sources, and cppcheck analyzes C sources and headers. The script runs both available analyzers and reports errors and warnings.
