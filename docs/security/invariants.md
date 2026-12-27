# Security invariants

These requirements govern new changes and guide remediation of existing gaps.
They are not claims that every existing path already conforms. A security-
sensitive change must not create a new violation or weaken an existing control.
If full verification is unavailable, record the gap and obtain explicit
maintainer review before claiming conformance. A confirmed unsafe boundary
requires remediation or an explicit, documented release-risk decision; do not
silently waive a failed gate. Review all affected platforms and configurations.

| ID | Requirement | Evidence expected |
| --- | --- | --- |
| SEC-001 | Preserve upstream security controls; review any deviation or replacement against the relevant upstream baseline. | Source diff, rationale, regression test. |
| SEC-002 | Use the least privileges, capabilities and inherited resources needed by each process. | Effective token/UID, job, handle/FD and capability audit. |
| SEC-003 | Keep host-resident TIP code and access to host resources narrowly scoped; do not add unnecessary high-privilege behavior. | Call graph and elevated/isolated host tests. |
| SEC-004 | Establish endpoint authorization appropriate to the platform and threat before sensitive IPC; distinguish peer identity from filesystem permissions. | Negative peer tests, permissions and transport review. |
| SEC-005 | Validate IPC and external data formats, sizes, arithmetic, ranges and lifetimes before use. | Malformed-input tests, fuzzing or equivalent evidence. |
| SEC-006 | Bound waits, allocation, queued work and inference; cancel safely on disconnect or shutdown. | Timeout, cancellation and resource tests. |
| SEC-007 | A failed mandatory security check must not fall back to unrestricted execution or an untrusted endpoint. | Failure injection and launch/IPC tests. |
| SEC-008 | Do not launch tools or open external resources from restricted/high-privilege contexts without an explicitly authorized safe path. Resolve executable paths through trusted installation identity. | Tool-launch and path review, runtime tests. |
| SEC-009 | Never trust pointers, handles or object ownership supplied through untrusted messages; validate or use owned in-process data with explicit lifetimes. | Message boundary and lifecycle tests. |
| SEC-010 | Minimize context and sensitive data; preserve distinct private, incognito and password semantics. No password context acquisition, Zenz export or persistent learning; no unauthorized private/secret data in logs. | Synthetic context, pending-work transition, learning and logging tests. |
| SEC-011 | Do not add installed-runtime Internet communication or telemetry. Build-time downloads are separate. Follow the existing offline policy. | Offline source, package and runtime checks. |
| SEC-012 | Restrict Zenz inference transport to the intended local endpoint, authenticate as appropriate and protect generated credentials. Do not confuse loopback with same-user isolation. | Binding, authorization, proxy, credential and lifecycle checks. |
| SEC-013 | Treat model output as untrusted text; validate before adoption. Never interpret model output as executable commands or authority. | Output-validation and adoption tests. |
| SEC-014 | Verify executable, model, dictionary and dependency identity as appropriate; privileged paths must not load from untrusted writable locations. | Locks, hash, provenance and installed ACL/ownership audit. |
| SEC-015 | Installer, updater and uninstaller must preserve OS security boundaries and avoid unintended privilege grants or filesystem changes. | Package/script review and clean install/upgrade/uninstall checks. |
| SEC-016 | Manage only processes and resources owned by the intended lifecycle; do not act on unrelated or reused identities. | Cancellation, crash, stale identity and noninterference tests. |
| SEC-017 | Publish only explicitly approved release artifacts whose identity and verification evidence match the intended source and target; test signing is not production signing. | Hash, source, architecture, signing and release evidence. |
| SEC-018 | Add focused security regression tests when practical; do not disable or weaken existing security checks for convenience. | Positive and negative tests, CI results or documented limitation. |
| SEC-019 | Distinguish source inspection, test results, installed-state verification and residual risk; no unsupported security guarantees. | Reproducible evidence and explicit unknowns. |
| SEC-020 | Preserve compatibility, input quality and latency without bypassing security boundaries; prefer safe ordinary conversion if optional Zenz fails. | Functional and security regression results. |
| SEC-021 | Minimize CI credentials and permissions, pin external actions/dependencies appropriately, and separate trusted release/signing from untrusted changes. | Workflow review, identity locks and permission checks. |

## Existing verification entry points

These are useful starting points, not a complete enforcement matrix:

- The [Windows regression checks](windows_security_checks.md) map synthetic
  replay, logging and input transitions to SEC-010, SEC-018 and SEC-020.
  See `tools/tests/test_mozkey_diagnostic_policy.py`, `src/client/client_test.cc`,
  `src/session/session_test.cc` and `src/win32/tip/tip_surrounding_text_test.cc`.
- For SEC-011, SEC-014 and SEC-019, `tools/check_windows_product_offline.py`
  compares staged files and saved package records for supported layouts.
  Verify installed files and runtime network behavior separately.
- For SEC-002, SEC-016 and SEC-019, `tools/mozkey_sandbox_evidence.py`
  compares supplied records for the same launch route and scenario. It
  leaves missing observations unverified and performs no process inspection.
- Windows offline: `tools/check_no_network_symbols.py`,
  `tools/check_no_network_imports.py`, `tools/check_no_network_strings.py`,
  `.github/workflows/secure-offline.yaml`.
- macOS offline: `tools/check_macos_offline_source.py`,
  `tools/tests/test_macos_offline_audit.py`,
  `.github/workflows/macos_secure_offline.yml`.
- Zenz: `src/session/zenz_named_pipe_client_test.cc`,
  `src/session/zenz_unix_socket_client_test.cc`,
  `src/session/zenz_client_factory_test.cc`,
  `src/zenz_scorer/posix_server_test.cc`,
  `src/zenz_scorer/llama_server_process_test.cc`,
  `src/session/zenz_output_validator_test.cc`.
- Runtime locks and release: `tools/zenz_runtime/runtime_lock.py`,
  `.github/workflows/zenz_runtime_lock.yml`,
  `.github/workflows/windows-release-candidate.yml`,
  `.github/workflows/macos_zenz_installable_candidate.yml`,
  `.github/workflows/macos_zenz_formal_package_dual_native.yml`,
  `.github/workflows/signpath-test.yml`.

## Change review contract

For a security-sensitive change, identify affected SEC IDs and trust boundaries,
explain why the design is safe, include failure-path tests where feasible,
and record platform/build/package/runtime validation and limitations. Existing
[offline policy](offline_guarantee.md), [macOS audit](macos_offline_audit.md)
and [release checklist](release_checklist.md) are not superseded. A document
or an agent instruction alone is not enforcement. Add automated tests and
CI checks incrementally, with explicit scope and evidence.
