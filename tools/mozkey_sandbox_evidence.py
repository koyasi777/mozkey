#!/usr/bin/env python3
"""Compare two normalized Windows sandbox records offline, one scenario at a time.

Use --template to print an unmeasured draft. In the expected record keep
the applicable roles and select the optional facts to check. Fill in values
from a reviewed contract or independent baseline. In the observation, null
means unavailable. Use --expected baseline.json --observed observation.json.

Use the same source and scenario in each record: FIXTURE for simulated
values, INSTRUMENTED for a test build, VM for isolated product observations.
DIRECT is a standalone launch, never evidence for a TIP32 or TIP64 launch.
A verified limit needs job_source=TARGET_HANDLE (or SELF for instrumentation).

Each artifact's package hash, OS build, and test run belong in the external
test record. image_verified means the process image matched that artifact
and role. operation_ok requires the role's actual operation (e.g. scoring,
not fallback). profile_{read,write} mean verified permissions on a synthetic
profile, not merely recorded activity. An active_limit of "NONE" means no
such limit. SELF means the target's own measurement in a test build. Never
attribute the external observer's immediate Job to the target.

Exit 0 indicates agreement for only the selected facts. It never certifies a
sandbox. 1 = differences, 2 = incomplete/incomparable, 3 = invalid input.
No process inspection, OS changes, or private input data are needed here.
"""

import argparse
import json
from pathlib import Path
import sys


SCOPE = {
    "source": ("FIXTURE", "INSTRUMENTED", "VM"),
    "channel": ("LEGACY", "DEDICATED"),
    "arch": ("x64", "arm64"),
    "variant": ("base", "nano", "medium"),
    "route": ("TIP32", "TIP64", "DIRECT"),
    "host": ("DESKTOP", "BROWSER", "APPCONTAINER", "ELEVATED", "MULTIPLE"),
    "scenario": ("COLD", "REUSE", "MODEL_CHANGE", "RECONNECT",
                 "HOST_EXIT", "OWNER_EXIT", "OWNER_FAILURE"),
}
ROLES = {"server", "renderer", "mitsume", "scorer", "llama"}
CORE = {"image_verified", "same_session", "primary_il", "job_member",
        "operation_ok", "lifetime"}
IL = ("UNTRUSTED", "LOW", "MEDIUM", "MEDIUM_PLUS", "HIGH", "SYSTEM", "OTHER")
ENUMS = {
    "primary_il": IL,
    "initial_thread_il": IL + ("NO_TOKEN",),
    "steady_thread_il": IL + ("NO_TOKEN",),
    "job_source": ("TARGET_HANDLE", "SELF", "OBSERVER"),
    "lifetime": ("RUNNING", "REUSED", "RESTARTED", "EXITED"),
}
JOB_LIMITS = {"active_limit", "kill_on_close", "ui_restricted"}
FACTS = CORE | JOB_LIMITS | set(ENUMS) | {
    "has_restricting_sids", "privileges_match", "parent_job", "handles_match",
    "model_loaded", "profile_read", "profile_write", "loopback_only",
}


def template():
    scope = {key: values[0] for key, values in SCOPE.items()}
    scope.update(channel="DEDICATED", variant="medium", route="TIP64")
    fields = {
        "server": {"initial_thread_il", "steady_thread_il", "has_restricting_sids",
                   "privileges_match", "job_source", "active_limit", "ui_restricted"},
        "renderer": set(),
        "mitsume": {"job_source", "kill_on_close", "handles_match", "model_loaded"},
        "scorer": {"loopback_only"},
        "llama": {"job_source", "kill_on_close", "model_loaded", "loopback_only"},
    }
    scope["roles"] = {role: dict.fromkeys(sorted(CORE | extra))
                      for role, extra in fields.items()}
    return scope


def _unique(pairs):
    result = dict(pairs)
    if len(result) != len(pairs):
        raise ValueError
    return result


def _valid_value(key, value):
    if value is None:
        return True
    if key in ENUMS:
        return value in ENUMS[key]
    if key == "active_limit":
        return value == "NONE" or (type(value) is int and 1 <= value <= 0xffffffff)
    return type(value) is bool


def _validate(record, *, expected):
    if not isinstance(record, dict) or set(record) != set(SCOPE) | {"roles"}:
        raise ValueError
    if any(record[key] not in choices for key, choices in SCOPE.items()):
        raise ValueError
    roles = record["roles"]
    if not isinstance(roles, dict) or not roles.keys() <= ROLES:
        raise ValueError
    if expected and not roles:
        raise ValueError
    if record["variant"] == "base" and "mitsume" in roles:
        raise ValueError
    for facts in roles.values():
        if not isinstance(facts, dict) or not facts.keys() <= FACTS:
            raise ValueError
        if expected and not CORE <= facts.keys():
            raise ValueError
        if not all(_valid_value(k, v) for k, v in facts.items()):
            raise ValueError
        if facts.get("job_member") is False and any(
                facts.get(k) is not None for k in JOB_LIMITS):
            raise ValueError


def compare(expected, observed):
    """Only validated field names and category labels appear in the summary."""
    _validate(expected, expected=True)
    _validate(observed, expected=False)
    result = {
        "scope": {key: observed[key] for key in SCOPE},
        "matched": 0, "differences": [], "unknown": [],
    }
    for key in SCOPE:
        if expected[key] != observed[key]:
            result["unknown"].append("scope." + key)
    if result["unknown"]:
        return result

    actual = observed["roles"]
    for role in sorted(actual.keys() - expected["roles"].keys()):
        result["differences"].append(role + ".unexpected")
    for role, contract in sorted(expected["roles"].items()):
        facts = actual.get(role, {})
        source = facts.get("job_source")
        job_verified = source == "TARGET_HANDLE" or (
            source == "SELF" and observed["source"] in ("INSTRUMENTED", "FIXTURE"))
        for key, wanted in sorted(contract.items()):
            value = facts.get(key)
            field = role + "." + key
            if (value is None or wanted is None
                    or (key in JOB_LIMITS | {"job_source"} and not job_verified)
                    or (key in JOB_LIMITS and facts.get("job_member") is not True)):
                result["unknown"].append(field)
            elif value != wanted:
                result["differences"].append(field)
            else:
                result["matched"] += 1
    return result


def _read(path):
    with path.open("rb") as stream:
        data = stream.read(65537)
    if len(data) > 65536:
        raise ValueError
    return json.loads(data, object_pairs_hook=_unique)


class _Parser(argparse.ArgumentParser):
    def error(self, message):
        # argparse normally echoes unknown arguments, including private paths.
        self.exit(3, 'Invalid arguments. Use --help.\n')


def main(argv):
    parser = _Parser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter,
                     allow_abbrev=False)
    parser.add_argument("--template", action="store_true")
    parser.add_argument("--expected", type=Path)
    parser.add_argument("--observed", type=Path)
    args = parser.parse_args(argv)
    if args.template and not (args.expected or args.observed):
        print(json.dumps(template(), indent=2))
        return 0
    summary = {"comparison": "INVALID", "runtime": "NOT_ATTESTED"}
    try:
        if args.template or not args.expected or not args.observed:
            raise ValueError
        summary.update(compare(_read(args.expected), _read(args.observed)))
    except (OSError, ValueError, RecursionError):
        # Do not echo paths, arbitrary JSON keys, invalid data, or tracebacks.
        print(json.dumps(summary))
        return 3
    if summary["differences"]:
        status, code = "DIFFERENT", 1
    elif summary["unknown"]:
        status, code = "UNVERIFIED", 2
    else:
        status, code = "MATCH", 0
    summary["comparison"] = status
    print(json.dumps(summary, sort_keys=True))
    return code


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
