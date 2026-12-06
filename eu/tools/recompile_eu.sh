#!/usr/bin/env bash
# The work is done by recompile_eu.py, which Windows runs without a shell.
exec python3 "$(dirname "${BASH_SOURCE[0]}")/recompile_eu.py" "$@"
