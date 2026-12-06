#!/usr/bin/env bash
# The work is done by build_eu_elf.py, which Windows runs without a shell.
exec python3 "$(dirname "${BASH_SOURCE[0]}")/build_eu_elf.py" "$@"
