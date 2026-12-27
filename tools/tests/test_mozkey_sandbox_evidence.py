"""Offline contract tests. All observations below are invented, never collected."""

import contextlib
import copy
import io
import json
from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import mozkey_sandbox_evidence as evidence


def fixture():
    doc = evidence.template()
    sample = dict(image_verified=True, same_session=True, primary_il="LOW",
                  job_member=True, operation_ok=True, lifetime="RUNNING",
                  job_source="TARGET_HANDLE")
    doc["roles"] = {
        "server": dict(sample, active_limit=1, ui_restricted=True,
                       initial_thread_il="MEDIUM", steady_thread_il="NO_TOKEN"),
        "mitsume": dict(sample, kill_on_close=True, model_loaded=True),
    }
    return doc


class SandboxEvidenceTest(unittest.TestCase):
    def setUp(self):
        self.expected = fixture()
        self.observed = copy.deepcopy(self.expected)

    def run_check(self, observed_bytes=None):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            baseline = root / "baseline.json"
            actual = root / "observed.json"
            baseline.write_text(json.dumps(self.expected), encoding="utf-8-sig")
            if observed_bytes is not None:
                actual.write_bytes(observed_bytes)
            else:
                actual.write_text(json.dumps(self.observed), encoding="utf-8")
            output = io.StringIO()
            with contextlib.redirect_stdout(output):
                code = evidence.main(["--expected", str(baseline), "--observed", str(actual)])
            self.assertNotIn(str(root), output.getvalue())
            result = json.loads(output.getvalue())
            self.assertEqual(result["runtime"], "NOT_ATTESTED")
            return code, result

    def test_template_is_unmeasured(self):
        self.expected = self.observed = evidence.template()
        code, result = self.run_check()
        self.assertEqual(code, 2)
        self.assertEqual(result["comparison"], "UNVERIFIED")
        self.assertEqual(result["matched"], 0)

    def test_matching_fixture_never_claims_runtime_pass(self):
        code, result = self.run_check()
        self.assertEqual((code, result["comparison"]), (0, "MATCH"))
        self.assertEqual(result["scope"]["source"], "FIXTURE")
        self.assertEqual(result["matched"], sum(map(len, self.expected["roles"].values())))

    def test_incomparable_scope_is_not_a_match(self):
        self.expected["source"] = "VM"
        for key, val in (("source", "FIXTURE"), ("source", "INSTRUMENTED"),
                         ("route", "DIRECT"), ("route", "TIP32"),
                         ("arch", "arm64"), ("scenario", "REUSE"),
                         ("channel", "LEGACY"), ("variant", "nano")):
            with self.subTest(key=key, val=val):
                self.observed = dict(self.expected, **{key: val})
                code, result = self.run_check()
                self.assertEqual(code, 2)
                self.assertEqual(result["unknown"], ["scope." + key])
                self.assertEqual(result["matched"], 0)

    def test_cannot_attribute_observer_job_or_test_build_to_vm(self):
        self.expected["source"] = self.observed["source"] = "VM"
        for source in ("OBSERVER", "SELF", None):
            self.observed["roles"]["server"]["job_source"] = source
            code, result = self.run_check()
            self.assertEqual(code, 2)
            self.assertIn("server.active_limit", result["unknown"])

    def test_job_membership_alone_is_insufficient(self):
        del self.observed["roles"]["server"]["active_limit"]
        self.observed["roles"]["server"]["ui_restricted"] = None
        code, result = self.run_check()
        self.assertEqual(code, 2)
        self.assertEqual(result["unknown"], ["server.active_limit", "server.ui_restricted"])

    def test_missing_role_and_wrong_limits_are_both_reported(self):
        del self.observed["roles"]["mitsume"]
        self.observed["roles"]["server"].update(
            primary_il="MEDIUM", steady_thread_il="LOW", active_limit="NONE")
        code, result = self.run_check()
        self.assertEqual(code, 1)
        self.assertIn("mitsume.operation_ok", result["unknown"])
        self.assertEqual(result["differences"], [
            "server.active_limit", "server.primary_il", "server.steady_thread_il"])

    def test_fallback_does_not_count_as_successful_inference(self):
        self.observed["roles"]["mitsume"]["operation_ok"] = False
        code, result = self.run_check()
        self.assertEqual(code, 1)
        self.assertEqual(result["differences"], ["mitsume.operation_ok"])

    def test_model_change_compares_each_lifetime_separately(self):
        self.expected["scenario"] = self.observed["scenario"] = "MODEL_CHANGE"
        self.expected["roles"]["mitsume"]["lifetime"] = "EXITED"
        code, result = self.run_check()
        self.assertEqual(code, 1)
        self.assertEqual(result["differences"], ["mitsume.lifetime"])

    def test_forbid_unexpected_roles_and_base_with_mitsume(self):
        self.observed["roles"]["renderer"] = self.observed["roles"]["server"]
        self.assertEqual(self.run_check()[0], 1)
        self.expected["variant"] = "base"
        self.assertEqual(self.run_check()[0], 3)

    def test_reject_empty_contract_and_bool_as_limit(self):
        self.observed["roles"]["server"]["active_limit"] = True
        self.assertEqual(self.run_check()[0], 3)
        self.expected["roles"] = self.observed["roles"] = {}
        self.assertEqual(self.run_check()[0], 3)

    def test_duplicate_field_is_invalid_even_when_values_agree(self):
        raw = json.dumps(self.observed)
        duplicate = raw.replace('{', '{"source":"FIXTURE",', 1).encode()
        self.assertEqual(self.run_check(duplicate)[0], 3)
        # Windows PowerShell can write redirected JSON as UTF-16 with BOM.
        self.assertEqual(self.run_check(raw.encode("utf-16"))[0], 0)

    def test_instrumentation_can_describe_its_own_job(self):
        self.expected["source"] = self.observed["source"] = "INSTRUMENTED"
        for record in (self.expected, self.observed):
            record["roles"]["server"]["job_source"] = "SELF"
        self.assertEqual(self.run_check()[0], 0)
        self.observed["roles"]["server"]["job_member"] = False
        self.assertEqual(self.run_check()[0], 3)

    def test_private_or_malformed_input_is_never_echoed(self):
        self.observed["roles"]["server"]["private-field"] = "sensitive-placeholder"
        for data in (None, b'{"token":"sensitive-placeholder"}', b'{',
                     b'{"roles":{},"roles":{}}', b"X" * 65537):
            code, result = self.run_check(data)
            self.assertEqual(code, 3)
            self.assertEqual(result, {"comparison": "INVALID", "runtime": "NOT_ATTESTED"})


if __name__ == "__main__":
    unittest.main()
