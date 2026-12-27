# Windows security regression checks

Scope: Windows OSS, including the diagnostic policy intended for a future
dedicated build. A static check, a mock transport and an installed product
answer different questions. Do not use any result here as a shipping approval.

## Diagnostic data and input transitions

- SEC-010, SEC-018, SEC-020. Keep recovery state in memory. In Windows OSS,
  do not create or extend a playback snapshot. Leave existing files alone.
  The failure path still clears its recovery state. Client logging keeps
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

## Offline evidence

SEC-011, SEC-012, SEC-014, SEC-015, SEC-019. From the repository root, run
the following with Python 3.11 or newer.

~~~text
python -I -B -X utf8 -m unittest discover -s tools/tests -p test_mozkey_diagnostic_policy.py
python -I -B -X utf8 -m unittest discover -s tools/tests -p test_windows_product_offline.py
python -I -B -X utf8 -m unittest discover -s tools/tests -p test_mozkey_sandbox_evidence.py
python -B tools/check_no_network_symbols.py
python -B tools/check_windows_product_offline.py --review-layouts
python -B tools/check_windows_product_offline.py --product-run <completed-run-directory>
~~~

The final command is optional. It expects one trusted, completed x64 V10 or
V10.1 build directory with product-inputs.json, product-inputs and product.
It reads saved table projections, two blocked package hashes and staged
files. It never executes payloads, re-extracts cabinets or changes firewall
rules. The independent role snapshot and component locks describe only
the reviewed base/nano/medium builds. Reconcile a layout change with the
installer owner. Do not regenerate expected values from the files being
tested. The installed paths and actual outbound rules need separate review.

Generic scans use --require-targets in the existing binary workflow and
include both mozc and mozkey_ names. They cannot establish complete coverage.
The dedicated layout check enumerates every expected EXE and DLL, including
the x86 TIP and third-party files. Ordinary and RVA-based delay imports,
ASCII and UTF-16LE markers are static signals. Unsupported delay formats
require review. Only the exact scorer names have WinHTTP and Winsock
exceptions. The separately reviewed llama-server must match its pin.
Local endpoint use, loaded modules, dynamic calls, dependency provenance
and network behavior need independent evidence. A recorded digest is not
a signature. External worker source and model quality are out of scope.

## Sandbox records

SEC-007, SEC-016, SEC-019. Use tools/mozkey_sandbox_evidence.py --template
to obtain an unmeasured JSON example. Compare independently prepared records
with --expected and --observed. Keep scope, image identity and acquisition
method consistent. Capture no text, credentials, command lines or user paths.
Keep the run ID, OS build, package hash and latency evidence separately.
Missing evidence stays unknown. A job observed in a different process does
not establish a target process limit. No process is opened, launched or
restricted by this comparator. Compare actual behavior in a disposable VM
before considering a change to AI process privileges.
