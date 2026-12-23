#!/bin/bash
# harness/gdb.sh BREAKPOINT SCRIPT: run until BREAKPOINT and print the guest call stack.
export LIBGL_ALWAYS_SOFTWARE=1 EGL_PLATFORM=surfaceless
exec timeout "${LIMIT:-60}" gdb -q -batch -ex 'set pagination off' -ex 'handle SIGSEGV SIGUSR1 SIGUSR2 nostop noprint pass' -ex 'set breakpoint pending on' -ex "break $1" \
  -ex "run $HOME/.cache/tod-game $HOME/.cache/tod-state < '$2'" -ex 'bt 25' ${3:+-ex "$3"} "$HOME/.cache/tod-harness/tod_host" 2>&1 | grep -v '^\[New\|debuginfod\|^$'
