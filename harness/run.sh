#!/bin/bash
# Boot the harness with a script: harness/run.sh SCRIPT
export LIBGL_ALWAYS_SOFTWARE=1 EGL_PLATFORM=surfaceless
exec "$HOME/.cache/tod-harness/tod_host" "$HOME/.cache/tod-game" "$HOME/.cache/tod-state" < "$1" 2>&1
