# Windows security regression checks

These checks cover Windows OSS and the reviewed development layouts.
Use the [architecture](architecture.md), [threat model](threat_model.md)
and [security invariants](invariants.md) to identify the relevant boundary.
A static check, a mock transport and an installed product
answer different questions. Do not use any result here as a shipping approval.

## Diagnostic data and input transitions

- SEC-010, SEC-018, SEC-020. Keep recovery state in memory. In Windows OSS,
  do not create or extend the `query_of_death.log` snapshot. Leave existing
  files alone. See [reporting guidance](../../SECURITY.md) before sharing logs.
  `DumpQueryOfDeath` still clears replay history. Client logging keeps
  command and error categories. Shared Session and Renderer code also omits
  message bodies on other platforms. No dictionary or learning format changes.
- The three PlaybackPrivacyTest.SecurityS1 cases use a temporary profile and
  mock IPC. They simulate session expiry, replay failure and both retry
  outcomes. Synthetic markers cover reading, left and right context, a
  candidate, reference text and result. A non-stripped opt build exercises
  logging. A stripped build alone cannot demonstrate log filtering.
- The four SecurityS3 cases use synthetic data and exercise Nagamochi history,
  identical readings across input scopes, protected callbacks before and after
  submission, and disagreement between two TSF scope reads. They do not
  exercise a live TSF host, real inference or persistence across reboot.
- For isolated Windows verification only, compile both tools and tests with
  MOZKEY_TEST_PROFILE_ONLY=1, set MOZKEY_TEST_PROFILE_DIR to a fresh local
  directory for exec actions, target actions and tests, and give GoogleTest
  an explicit temporary --log_dir. The macro makes the default profile
  resolver require the test directory. Normal builds ignore the variable.
  Never distribute these verification binaries.

For a host test, record whether the host actually supplied `IS_PRIVATE`.
Exercise ordinary input, private input, Incognito mode and password fields
separately, then return to ordinary input with the same reading. Check new
Mitsume requests separately from nagamochi correction, temporary history,
saved reference text and persistent feedback. The tests above do not establish
how every host reports scope changes or when a worker receives data.

## Offline evidence

SEC-011, SEC-012, SEC-014, SEC-015, SEC-019. From the repository root, run
the following with Python 3.11 or newer.

~~~text
python -I -B -X utf8 -m unittest discover -s tools/tests -p test_mozkey_diagnostic_policy.py
python -I -B -X utf8 -m unittest discover -s tools/tests -p test_windows_product_offline.py
python -I -B -X utf8 -m unittest discover -s tools/tests -p test_mozkey_sandbox_evidence.py
python -B tools/check_no_network_symbols.py
python -B tools/check_windows_product_offline.py --review-layouts
~~~

`--review-layouts` lists the expected roles and proposed outbound paths for
the reviewed x64 base, nano and medium variants. It reads no product payload
and makes no firewall changes. Run the separate product check only with a
trusted, completed build directory matching the V10/V10.1 build-only
contract. Check the recorded layout before using outputs of a later build.
Set `$RunDirectory` to the directory containing `product-inputs.json`,
`product-inputs` and `product`.

~~~powershell
python -B tools/check_windows_product_offline.py --product-run "$RunDirectory"
if ($LASTEXITCODE -ne 0) { throw 'Static product review incomplete' }
~~~

This command compares saved table projections, two blocked package hashes
and staged files. It never executes payloads or re-extracts cabinets.
Reconcile layout changes with the installer owner. Keep the expected roles
and component locks independent of the files under review.

| Result | Interpretation |
| --- | --- |
| `INCOMPLETE` (exit 1) | The checker stopped at a failure. Keep the finding and any unchecked roles open. |
| `MATCH` (exit 0) | The checked records and staged bytes satisfy this static policy. The development packages remain blocked. |

For example, a `ws2_32.dll` import in Qt Core and a `telemetry` string
in a Visual C++ runtime export name are distinct review items. Identifying
an imported function or an export name can explain a match. It does not
establish network activity, verify the publisher or grant an exception.
Track the exact files and observations separately. For release evidence,
follow the [offline policy](offline_guarantee.md) and
[release checklist](release_checklist.md).

The manual binary workflow uses `--require-targets` for generic scans of
`mozc*` and `mozkey_*` binaries. An empty search then fails. A nonempty
search can still omit dependencies.

The dedicated layout check enumerates every expected EXE and DLL, including
the x86 TIP and third-party files. Ordinary and RVA-based delay imports,
ASCII and UTF-16LE markers are static signals. Unsupported delay formats
require review. Only the exact scorer names have WinHTTP and Winsock
exceptions. The separately reviewed llama-server must match its pin.
Local endpoint use, loaded modules, dynamic calls, dependency provenance
and network behavior need independent evidence. A recorded digest is not
a signature. External worker source and model quality are out of scope.

## Sandbox records

SEC-007, SEC-016, SEC-019. Use `python -B tools/mozkey_sandbox_evidence.py --template`
to obtain an unmeasured JSON example. Compare independently prepared records
with `--expected` and `--observed`. Keep scope, image identity and acquisition
method consistent. Capture no text, credentials, command lines or user paths.
Keep the run ID, OS build, package hash and latency evidence separately.
Missing evidence stays unknown. A job observed in a different process does
not establish a target process limit. No process is opened, launched or
restricted by this comparator. Compare actual behavior in a disposable VM
before considering a change to AI process privileges.

For each observation, distinguish the converter, renderer, Mitsume worker,
correction scorer and llama runtime. Record the launch route and which
process supplied the measurement. A kill-on-close job helps with cleanup.
It does not establish reduced file access or network privileges. Verify
ordinary conversion and recovery as well as active scoring when comparing
process configurations.
