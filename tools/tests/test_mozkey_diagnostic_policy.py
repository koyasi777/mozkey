"""Offline S1 source checks for known diagnostic paths, not a C++ dataflow test."""

from pathlib import Path
import re
import unittest


SRC = Path(__file__).resolve().parents[2] / "src"


def desktop_client(defines):
    # Some platforms retain diagnostics in client.cc. Handle its simple
    # defined() expressions explicitly, failing on unfamiliar directives.
    def term(token):
        match = re.fullmatch(r"(!?)\s*defined\s*\(\s*(\w+)\s*\)", token.strip())
        if not match:
            raise AssertionError(f"Unsupported client condition: {token}")
        return (match[2] in defines) != bool(match[1])

    active = [True]
    result = []
    source = (SRC / "client/client.cc").read_text(encoding="utf-8")
    for line in source.replace("\\\n", " ").splitlines():
        directive = re.match(r"\s*#\s*(if\w*|elif|else|endif)\b(.*)", line)
        if not directive:
            if all(active):
                result.append(line)
            continue
        kind, expression = directive.groups()
        expression = expression.split("//")[0].strip()
        if kind == "if":
            active.append(any([all([term(t) for t in part.split("&&")])
                               for part in expression.split("||")]))
        elif kind in ("ifdef", "ifndef"):
            active.append((expression in defines) != (kind == "ifndef"))
        elif kind == "else":
            active[-1] = not active[-1]
        elif kind == "endif":
            active.pop()
        else:
            raise AssertionError(f"Unsupported client directive: {kind}")
    if active != [True]:
        raise AssertionError("Unbalanced client conditionals")
    return "\n".join(result)


def diagnostic_expressions(source):
    # Remove literal text so a label like "Unknown command" is harmless.
    source = re.sub(r'"(?:\\.|[^"\\])*"|//[^\n]*|/\*.*?\*/', '""', source, flags=re.S)
    return "\n".join(re.findall(
        r"\b(?:LOG|DLOG|MOZC_D?VLOG|MozcLeftContextDebugOutput)\s*\([^;]*;",
        source))


class DiagnosticPolicyTest(unittest.TestCase):
    def test_windows_client(self):
        self.check_client("_WIN32", (False, True))

    def test_linux_client(self):
        self.check_client("__linux__", (False,))

    def check_client(self, platform, layouts):
        for dedicated in layouts:
            for debug in (False, True):
                defines = {platform, "DEBUG" if debug else "NDEBUG"}
                if dedicated:
                    defines.add("MOZKEY_DEDICATED_WINDOWS")
                source = desktop_client(defines)
                with self.subTest(dedicated=dedicated, debug=debug, path="snapshot"):
                    dump = re.search(r"(?ms)^void Client::DumpHistorySnapshot\([^{}]*"
                                     r"\{(.*?)^\}", source)
                    self.assertIsNotNone(dump)
                    self.assertNotRegex(dump[1], r"OutputFileStream|GetUserProfileDirectory"
                                                r"|history_inputs_")
                    self.assertRegex(source, r"Client::DumpQueryOfDeath\(\)\s*\{[^}]*"
                                             r"\bResetHistory\(\)\s*;")
                with self.subTest(dedicated=dedicated, debug=debug, path="logs"):
                    logs = diagnostic_expressions(source)
                    metadata = (r"\b(?:history_inputs_\s*\.\s*size|input\s*\.\s*type"
                                r"|output\s*->\s*error_code)\s*\(\s*\)")
                    self.assertNotRegex(re.sub(metadata, "", logs),
                                        r"\b(?:history_inputs_|input|output|mode|arg|extra_arg)\b")

    def test_unix_ipc_errors(self):
        logs = diagnostic_expressions((SRC / "ipc/unix_ipc.cc").read_text(encoding="utf-8"))
        self.assertRegex(logs, r"\bstrerror\s*\(")
        self.assertNotRegex(logs, r"\b(?:msg|request|response|server_address)\b")

    def test_session_errors_and_context(self):
        logs = diagnostic_expressions((SRC / "session/session.cc").read_text(encoding="utf-8"))
        self.assertNotRegex(logs, r"\b(?:command|client_context|preceding_text|following_text)\b")

    def test_session_and_renderer_commands(self):
        for filename in ("session/session_server.cc", "renderer/renderer_client.cc",
                         "renderer/renderer_server.cc", "renderer/win32/win32_server.cc",
                         "renderer/qt/qt_server.cc", "renderer/qt/qt_window_manager.cc"):
            with self.subTest(filename=filename):
                logs = diagnostic_expressions((SRC / filename).read_text(encoding="utf-8"))
                metadata = r"\bcommand\s*\.\s*(?:input\(\)\s*\.\s*)?type\(\)"
                self.assertRegex(logs, metadata)
                self.assertNotRegex(re.sub(metadata, "", logs), r"\bcommand\b")
