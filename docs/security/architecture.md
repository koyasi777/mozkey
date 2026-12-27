# Security architecture

## Status and scope

The original cross-platform baseline was
`fa90baa67fa5429625a4da824f9ac4e2ab379aac` (2026-12-07). This document
also covers selected Windows OSS changes in this tree. The descriptions
reflect source code. Installed releases, Android and other integrations
require separate verification.

The source references are navigation aids, not a complete call graph.
Normative requirements are in [invariants.md](invariants.md); assumptions and
adversaries are in [threat_model.md](threat_model.md). Existing offline
contracts and release checks remain applicable.

## Runtime boundaries

The Windows and macOS builds here use nagamochi for AI correction.
The scorer, configuration and transport still use Zenz names in the source.
The model is identified in `src/zenz_runtime/llama_runtime.lock.json`.
Mitsume scores candidates through a separate worker. Permission to request
one operation does not imply permission to request the other.

| Boundary | Source-level design | Verification still required |
| --- | --- | --- |
| Windows host / TIP | TSF DLL executes in the host's process; input, context and UI callbacks cross the application boundary. Conventional renderer and immersive in-process renderer are distinct paths. | Actual tokens, desktops, AppContainer/LPAC compatibility, message and tool-launch authorization. |
| Windows client / converter | Named-pipe IPC; the regular launcher requests a non-admin primary token, restricted impersonation token, low integrity and job restrictions. | All launch paths, effective tokens, installed ACLs, IPC peer verification and failure behavior. |
| Windows converter / Mitsume | For eligible requests the converter sends filtered left context and candidate strings over inherited pipe handles. It assigns the suspended worker to a kill-on-close job before resuming it. | Effective permissions, inherited handles, model identity, scoring and cleanup after owner exit. |
| Windows converter / Zenz | Separate scorer process; named-pipe transport, server process/session/user/image checks before transmitting requests. | Effective token/job inheritance, endpoint permissions, impersonation policy and lifecycle on supported architectures. |
| macOS application / IME | InputMethodKit controller in the input method process; client calls acquire context. Secure Event Input is mapped to the password context and suppresses surrounding-text acquisition in the key path. | All input paths, focus transitions, applications with incomplete secure-input signaling. |
| macOS IME / converter and renderer | Mach IPC with named services declared by the converter and renderer LaunchAgents. This is not Windows named-pipe IPC. | Launch domains, service identity, installed ownership and actual message/peer authorization. |
| Linux IBus / converter | IBus integration and Unix IPC. The ordinary Unix client checks peer credentials and validates the expected server through IPCPathManager. | Actual desktop/session configuration, abstract or filesystem endpoint behavior, and package ownership. |
| POSIX converter / Zenz | Unix-domain socket; scorer uses owner checks, private directory and socket permissions, lock and deadline mechanisms. | Peer authorization assumptions, filesystem path integrity and same-UID threat limitations. |
| Zenz scorer / inference | Local HTTP inference to bundled llama-server, loopback address, randomized port and API key; Windows and POSIX implementations differ. | Effective egress restrictions, server identity and key handling, runtime/model integrity, resource limits. |
| Runtime / persistent data | Local configuration, dictionaries, history and Zenz feedback; context-dependent learning policy. | Storage permissions, sensitive-mode transitions, log and artifact hygiene, deletion and retention behavior. |
| Installer / OS | MSI custom actions and cache service; macOS PKG scripts, app bundle and LaunchAgents. | Elevated execution, service account, file ownership/ACLs, symlink/reparse-point safety, upgrade and uninstall. |

### Source navigation

- Windows host: `src/win32/tip/tip_text_service.cc`,
  `tip_keyevent_handler.cc`, `tip_surrounding_text.cc`,
  `tip_inprocess_renderer.cc` and `tip_lang_bar_menu.cc` in the same directory.
- Windows privilege/IPC: `src/base/run_level.cc`,
  `src/base/win32/win_sandbox.cc`, `src/client/server_launcher.cc`,
  `src/ipc/win32_ipc.cc`, `src/ipc/ipc_path_manager.cc`.
- Mitsume request selection, framing and Windows launch are in
  `src/session/session.cc`, `src/mitsume/protocol.cc` and
  `src/mitsume/nano_win.cc`.
- macOS: `src/mac/mozc_imk_input_controller.mm`,
  `src/ipc/mach_ipc.cc`, `src/mac/installer/LaunchAgents/`.
- Linux: `src/unix/ibus/mozc_engine.cc`, `src/ipc/unix_ipc.cc`.
- Zenz: `src/session/zenz_named_pipe_client.cc`,
  `src/session/zenz_unix_socket_client.cc`, `src/session/zenz_client_factory.cc`,
  `src/zenz_scorer/main.cc`, `src/zenz_scorer/main_posix.cc`,
  `src/zenz_scorer/posix_server.cc`, `src/zenz_scorer/llama_server_process.cc`,
  `src/zenz_scorer/llama_server_guard.cc`, `src/zenz_scorer/BUILD.bazel`.
- Persistence and policy: `src/session/session.cc`,
  `src/session/zenz_feedback_store.cc`, `src/session/zenz_context_sanitizer.cc`,
  `src/session/zenz_output_validator.cc`.
- Privileged installation: `src/win32/installer/installer_oss_64bit.wxs`,
  `src/win32/custom_action/`, `src/win32/cache_service/`,
  `src/mac/preflight_mozkey_release.sh`, `src/mac/installer/`.

## Privacy modes

The following meanings must remain distinct. They describe intended behavior
and selected existing checks, not exhaustive end-to-end verification.

- Normal input: conversion and personalization follow user settings.
- Windows `IS_PRIVATE` can still allow context and reuse of existing Zenz
  feedback. It suppresses new persistent Zenz learning, use of nagamochi
  history and reference text, and Mitsume scoring requests. The session
  invalidates the history reuse scope. Earlier ordinary entries can remain
  available to a later eligible composition.
- Incognito: must not read or write persistent Zenz observations. Verify all
  ordinary Mozc personalization paths separately. Incognito mode also
  suppresses new Mitsume scoring requests, temporary nagamochi history
  and saved reference text. Eligible corrections can still run locally.
- Password: do not acquire surrounding text or send password preedit to Zenz;
  do not persist learning. Secure Event Input on macOS is a signal used to
  select this context. OS/application signals may be incomplete.

See `src/session/session.cc` (personalization policy, manual correction) and
`src/win32/tip/tip_keyevent_handler.cc` (context propagation). Test transitions
and pending asynchronous requests, not just individual static flags.

## Recovery and diagnostics

The Windows OSS client keeps recent inputs in memory for session recovery.
In `src/client/client.cc`, `DumpHistorySnapshot` leaves the filesystem
untouched and `DumpQueryOfDeath` still clears the replay history. Client
request and response logs retain command and error categories. The shared
Session and Renderer paths also omit command bodies from the corresponding
logs on other platforms. The snapshot change applies only to Windows OSS.

The [Windows replay tests](windows_security_checks.md) use synthetic
inputs and a temporary profile. Installed logging, crash dumps and the
retention of any older snapshots require separate review.

## Offline and supply-chain contracts

[Offline design](offline_guarantee.md) distinguishes local inference from
Internet communication. [macOS offline audit](macos_offline_audit.md) explains
the limits of sampled socket checks. Windows firewall rules are best effort,
not an unconditional network sandbox; executable rules do not cover host TIP
DLLs. A loopback endpoint and a random API key do not establish a strong
security boundary against arbitrary same-user code execution. A Job Object or
process-lifetime guard is not, by itself, a sandbox.

Build-time dependency acquisition is distinct from installed runtime behavior.
Runtime/model locks, dictionary provenance, package identity checks and
SignPath test signing are existing mechanisms, not proof that every public
artifact is signed or that all dependencies are free of known vulnerabilities.
See [release checklist](release_checklist.md) and the release workflows.

## Evidence policy

For each boundary, retain source identity, build configuration, package hash,
actual installed process/file identity, relevant test results and residual
limitations as applicable. Never confuse a source-level mechanism with a
verified OS-enforced property. Keep detailed unresolved vulnerability findings
in a private report rather than this public architecture document.
