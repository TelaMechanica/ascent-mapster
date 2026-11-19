# Mapster+ boundary

CoT XML, ATAK integration, port6969, related mesh reception/forwarding, domain decoders, controls, tests, examples and documentation belong to this private component. Extract them from the legacy backend/UI/native sources; do not copy those references into public core. KMZ/KML import, GRG conversion and raster flattening also belong to Mapster+ under the operator amendment of 2026-11-01. Their implementation, UI, API routes, dependencies, tests and documentation must move with this component. Ordinary map/tile building and package management remain base features. A flattened output is an ordinary tile dataset: retaining or displaying that output does not grant the ability to run the private conversion tools.

Mapster+ requires Ascent Control+ for both installation and execution. Receiver access and actual receiver readiness remain additional conditions where used. This component cannot activate missing application capabilities. Upgrades retain the Mapster data/configuration namespace.

The legacy code is mixed; extraction and integration tests are still required. A folder name, hidden UI or edition toggle does not complete that work.
