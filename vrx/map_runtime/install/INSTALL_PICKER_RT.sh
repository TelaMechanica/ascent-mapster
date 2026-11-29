#!/bin/sh
# Retired prototype installer. It installed only one binary, overwrote live config,
# and created an unsupervised hook incompatible with the packaged lifecycle.
# Preserve the supported authenticated install/apply path as the only writer.
printf '%s\n' 'INSTALL_PICKER_RT.sh is superseded. Use ASCENT Control: INSTALL / UPDATE RUNTIME, then APPLY CONFIG TO RECEIVER.' >&2
exit 2
