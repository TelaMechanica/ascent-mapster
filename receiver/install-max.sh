#!/bin/sh
# ASCENT Mapster -- MAX receiver installer. SKELETON ONLY.
#
# Run through the selected, authenticated MAX WF's SSH session. This skeleton
# mirrors the structure of the Tracker installer (guarded, atomic, reversible)
# but the real guarded install/rollback for the Mapster map engine is NOT written
# in this pass.
#
# TODO (deferred receiver-deploy phase):
#   * stage the payload built by tools/build_max_receiver_package.py
#     (ascent_map_engine, ascent_runtime_bridge, libascent_frame_overlay.so,
#      ascent-start.sh, S99zascent) under /opt/ascent/,
#   * verify each member sha256 against the pinned qualification manifest,
#   * link the S99zascent init hook (sorts AFTER S99ar8030, see S99zascent),
#   * fail closed to stock GlassesUI if any step fails (no UART/JTAG recovery),
#   * preserve persistent widget layout state across the install.
set -eu
echo 'install-max.sh is a skeleton in this build; receiver deploy is deferred.' >&2
exit 2
