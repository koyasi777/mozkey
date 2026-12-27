# Threat model

This document specifies the review model for Mozkey, not an assertion that all
threats are mitigated. See [architecture](architecture.md) for data paths and
[invariants](invariants.md) for requirements.

## Assets and objectives

| Asset | Required property |
| --- | --- |
| Input, surrounding text, composition and candidate data | Confidentiality; use only for authorized input processing. |
| Dictionaries, settings, learning and feedback | Integrity, confidentiality and correct privacy-mode behavior. |
| OS/application privilege boundaries | No unauthorized privilege or capability expansion through the IME. |
| Executables, models, package scripts and release artifacts | Authenticity and integrity from source through installation. |
| Conversion and UI services | Bounded resource use, responsive input and safe recovery. |
| Build and signing credentials | Least privilege; no disclosure to untrusted code or artifacts. |

## Adversaries and assumptions

- A malicious or compromised application may supply malformed input, context,
  IPC or UI events. A Windows TIP is inside its host; it is not isolated from
  arbitrary code already running in that process.
- A local process of another user, session, integrity level or sandbox may
  attempt to access services, files or privileged operations. OS boundaries
  must be preserved, including during compatibility fixes.
- A malicious same-user process can access resources granted to that identity
  and may interfere with local endpoints. Same-UID/SID checks alone do not
  authenticate an application. Minimize exposure and do not promise protection
  against arbitrary same-user execution; isolation claims must be specific.
- Untrusted dictionary entries, model files, model responses and malformed
  protocol messages can trigger parser or resource failures. Treat them as data.
- Compromised dependencies, build actions, caches or release channels may alter
  build inputs or artifacts. Pin and verify inputs; separate untrusted builds
  from signing and publication authority.
- A remote adversary should not have a normal runtime network entry point.
  Local loopback, external content processed by a host, and compromised build
  inputs remain relevant attack surfaces.

A fully compromised OS/kernel or trusted administrator can defeat local IME
protections. This is not a reason to ignore privilege escalation from an
unprivileged process. Side channels, physical attacks, hostile firmware and
compromised signing infrastructure require separate assessment. OS input-mode
signals are not a reliable universal detector of sensitive text.

## Threat categories and verification targets

| Threat | Boundary / review target | Required evidence |
| --- | --- | --- |
| Spoofing | Named pipes, Mach services, Unix sockets, local inference, process identity | Endpoint authorization, rejection before sensitive data, correct scope. |
| Tampering | IPC, model/dictionary, configuration, installed files, build artifacts | Validation, protected ownership/ACLs, hashes and provenance. |
| Information disclosure | Context acquisition, logs, learning, diagnostics, networking | Synthetic sensitive-mode tests and actual network/storage checks. |
| Elevation of privilege | TIP, elevated hosts, service, installer, broker, child launch | Effective tokens/credentials, restricted launch, access-denial tests. |
| Denial of service | Parsing, blocking I/O, inference, worker lifecycle | Size/time bounds, cancellation, restart and noninterference tests. |
| Supply-chain compromise | Dependencies, CI, signing, release | Immutable identities, least privilege, exact artifact verification. |

### Windows recovery and delayed work

A diagnostic dump during session recovery could expose recent input and
context. Exercise replay failure with both retry outcomes. Check that the
client creates no snapshot and leaves any existing snapshot unchanged.
Verify that a successful retry returns the committed text. Use synthetic
markers with logging enabled.

A focus change can leave the same reading in a different field. Check the
input scope and request generation before accepting delayed results. Test
both cancellation before submission and rejection after submission. Once a
worker has received text, discarding its response cannot retract that text.
Treat candidate strings as sensitive even when the worker has no direct
access to the dictionary.

The [Windows regression checks](windows_security_checks.md) cover selected
transitions with synthetic data. Live host signals, worker access rights
and installed storage behavior require independent observations.

## Review and disclosure

Evaluate reachability, attacker prerequisites, trust-boundary crossing, impact,
existing mitigations, and evidence before labeling a finding a vulnerability.
Use synthetic data and isolated authorized environments. Do not treat a
missing defense-in-depth mechanism as proof of an exploitable issue. Record
findings privately via [SECURITY.md](../../SECURITY.md) when appropriate; public
architecture documents should describe requirements and limitations without
publishing unresolved vulnerability details.
