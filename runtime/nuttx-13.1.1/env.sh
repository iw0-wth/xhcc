# POSIX shell environment template; source with: . ./env.sh
# This syntax does not claim compatibility with the NuttX NSH interpreter.
# NSH users should use the literal iwasm --env commands in README.md.
export XHCC_PACKAGE_ROOT=/mnt/sd/packages
export XHCC_TMPDIR=/mnt/sd/tmp
export XHCC_OUTPUT_POLICY=no-replace
# The launcher also passes --env explicitly; host environment inheritance alone
# does not establish that WAMR exposes these variables to the WASI guest.
