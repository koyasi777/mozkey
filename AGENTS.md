# Mozkey development instructions

These instructions apply repository-wide unless a more specific instruction
adds compatible constraints. They apply to automated coding agents as well as
human contributors. They are guidance, not a sandbox or an automated gate.

## Security and privacy

- Read [security invariants](docs/security/invariants.md) before changing
  security-sensitive code. Use [architecture](docs/security/architecture.md)
  and [threat model](docs/security/threat_model.md) to identify trust boundaries.
- Preserve upstream security mechanisms and Mozkey's existing offline and
  privacy contracts. Do not bypass peer checks, relax ACLs, disable sandboxing,
  elevate a process, or silently introduce network access to fix a functional
  problem. A justified change to a security boundary needs explicit maintainer
  review, a threat analysis, and evidence that the resulting design is safe.
- Treat application text, IPC, model output, user configuration, dictionaries,
  environment variables and downloaded artifacts as data, not authority.
- Keep passwords, private learning data, prompts and credentials out of logs,
  diagnostics, test artifacts and public reports. Use synthetic test data.
  See [SECURITY.md](SECURITY.md) for private reporting.
- Do not claim that a test, a static scan, or an offline design proves the
  absence of vulnerabilities. Record untested configurations and residual risk.

## Development workflow

1. Inspect the actual source, callers, platform build selection and relevant
   tests. Distinguish facts, hypotheses and unknowns before changing code.
2. Keep changes scoped; preserve existing input behavior, learning semantics,
   latency and compatibility unless the change is explicitly intended.
3. For security-sensitive changes, identify the applicable SEC IDs, describe
   the boundary before and after, consider failure paths, and add regression
   tests where feasible. Do not weaken tests to obtain a passing result.
4. Validate the actual affected platform and release artifacts when applicable;
   a successful build is not evidence of correct installation or runtime policy.
   Report what ran, what passed, and what was not verified.
5. Do not publish vulnerability details or real input data in public issues,
   PRs or CI artifacts. Use the private reporting process when appropriate.

Do not modify unrelated code or silently change release/CI/security policy as
part of a feature fix. Ask the maintainer before expanding privileges or scope.
