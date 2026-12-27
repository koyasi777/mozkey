"""Synthetic tests for the isolated macOS runtime verifier. No tool invocation."""
from __future__ import annotations

from contextlib import redirect_stdout
import io
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest.mock import patch

import probe_nagamochi as probe


def reply(output=b"", code=0):
    return subprocess.CompletedProcess([], code, stdout=output, stderr=b"private path")


class MacProbeAssetsTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.server = Path(temp.name) / "server copy"
        self.server.write_bytes(b"fixture")

    def test_both_orders_require_two_exact_architectures_and_sign_the_copy(self):
        binary = str(self.server)
        for order in (b"x86_64 arm64\n", b"arm64  x86_64\n"):
            with self.subTest(order=order), patch.object(
                    subprocess, "run", side_effect=[reply(order), reply(), reply()]) as run:
                with redirect_stdout(io.StringIO()):
                    probe._prepare_mac_copy(self.server)
                self.assertEqual([c.args[0] for c in run.call_args_list], [
                    ["/usr/bin/lipo", "-archs", binary],
                    ["/usr/bin/codesign", "--force", "--sign", "-", binary],
                    ["/usr/bin/codesign", "--verify", "--strict", binary]])
                for call in run.call_args_list:
                    self.assertEqual(call.kwargs["timeout"], 30)
                    self.assertEqual(call.kwargs["stdin"], subprocess.DEVNULL)

    def test_reject_unexpected_archs_before_signing(self):
        for archs in (b"", b"x86_64", b"arm64", b"arm64 arm64 x86_64",
                      b"x86_64 arm64e", b"x86_64 arm64 i386"):
            with self.subTest(archs=archs), patch.object(
                    subprocess, "run", return_value=reply(archs)) as run:
                with self.assertRaisesRegex(probe.ProbeFailure, "^MacArchitectureMismatch$"):
                    probe._prepare_mac_copy(self.server)
                self.assertEqual(run.call_count, 1)

    def test_tool_failure_identifies_step_without_logging_paths(self):
        for i, label in enumerate(("MacLipo", "MacAdHocSign", "MacVerify")):
            sequence = [reply(b"arm64 x86_64"), reply()][:i] + [reply(code=17)]
            with self.subTest(label=label), patch.object(
                    subprocess, "run", side_effect=sequence) as run:
                with self.assertRaisesRegex(probe.ProbeFailure, "^" + label + "Exit17$"):
                    probe._prepare_mac_copy(self.server)
                self.assertEqual(run.call_count, i + 1)

    def test_tool_timeout_and_missing_tool(self):
        for exc, reason in ((subprocess.TimeoutExpired("lipo", 30), "MacLipoTimeout"),
                            (FileNotFoundError(2, "private path"), "MacLipoOS2")):
            with self.subTest(reason=reason), patch.object(subprocess, "run", side_effect=exc):
                with self.assertRaisesRegex(probe.ProbeFailure, "^" + reason + "$"):
                    probe._prepare_mac_copy(self.server)


if __name__ == "__main__":
    unittest.main()
