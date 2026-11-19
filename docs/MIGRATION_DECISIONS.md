# Operator decisions — GitHub and product migration

Recorded 2026-10-31. These decisions are requirements for migration work, not a claim that the existing application has already been split or hardware-qualified.

## Durable development

- GitHub becomes the durable project record for code, decisions, tasks, checks and handoffs.
- Codex and Claude Code share one authoritative instruction file, explicit task ownership, branches, pull requests and reviewable test evidence.
- Preserve the complete original local source/history/evidence. Do not push original unsanitized history to either destination.
- Proposed GitHub destinations: public TelaMechanica/ascent-control and private TelaMechanica/ascent-control-plus.

## One application

- Product names: Ascent Control and Ascent Control+.
- One shared application, user-data identity and public core. The private upgrade adds capabilities without forking the application or discarding settings/widgets.
- Service Mode implementation, access lifecycle, bootstrap assets and reproduction details belong exclusively to Ascent Control+.
- Features and widget actions that depend on those facilities must require their actual provider at execution. Menu visibility, a settings flag and an edition string do not grant access.
- Host product/capability availability is separate from a particular receiver's authorization, identity, connection and live state. Every existing device guard remains necessary.

## Widgets and Mapster+

- Widgets have independently versioned install/update paths; package and data-schema compatibility are checked before changes.
- Mapster+ requires an actual Ascent Control+ installation/capability provider. Base Ascent Control must refuse installation and execution, including direct API requests.
- CoT XML, ATAK integration, the associated mesh/listener/forwarding behavior and port6969 code, controls, tests, documentation and artifacts belong to Mapster+.
- Operator amendment 2026-11-01: KMZ/KML import, GRG conversion and raster flattening belong to Mapster+. Ordinary map/tile building and package management remain base Mapster features. This supersedes the earlier assignment of KMZ/GRG conversion to base Mapster.
- App/extension/widget update plans preserve configuration, support rollback and refuse dependency-breaking downgrades/removal.

## Privacy and history

- Remove personal account/computer names, personal home paths and cloud-folder paths from all published text, filenames, commit metadata and history.
- Remove real BBIDs, MAC addresses and retained operator device/session data. Where protocol tests require an identity, use generated synthetic fixtures; do not preserve real values in a published mapping.
- Scrub both repository destinations. New clean histories are required; deleting text in the tip commit is insufficient.
- Binaries, captures, screenshots, sealed assets, keys, logs and generated build output require separate review and are not blindly copied from the old tree.
- Keep provenance/qualification summaries without publishing the original identifying records. Do not transfer private mixed corpus content into the public repository.

## Current state and gates

Current working release remains the previously verified0.43.44 baseline. It has legacy consumer/industrial presentation flags and mixed backend/UI; those are not the new product boundary. Migration must not regress that local installation.

The initial audit found1571text files,111with personal references,368with private-access content,257with Mapster+ references and105binary files requiring review. Eight shared runtime/assets files combine access and Mapster+ concerns. This audit is not a finished sanitization or source split.

Public source must pass privacy, dependency, private-content and package-inventory checks. Existing Phase4.75 hardware findings remain truthful; product-migration work does not create hardware PASS, change scores or automatically authorize a production release. The earlier complete internal changelog remains local evidence; it is not suitable for blind public-history publication.

No project-wide public license was found. The operator has been asked to select one or leave that decision pending; no broad license grant will be invented.
