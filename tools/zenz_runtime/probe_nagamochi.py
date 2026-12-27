#!/usr/bin/env python3
"""Exercise a staged Nagamochi runtime with synthetic text only.

Run with python3 -B tools/zenz_runtime/probe_nagamochi.py on macOS or
python -B tools/zenz_runtime/probe_nagamochi.py on Windows. No downloads,
IME access, model updates, or changes to staged assets. A transport PASS
does not establish language quality, persistence, or end-to-end IME behavior.
"""
from __future__ import annotations

import argparse
import http.client
import json
import os
from pathlib import Path
import platform
import secrets
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import time

import runtime_lock
import stage_nagamochi

HOST = "127.0.0.1"
EOS = 3
STOP = [chr(i) for i in range(0xEE00, 0xEE10)] + ["\r", "\n"]
SILENT = dict(stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
              stderr=subprocess.DEVNULL)


class ProbeFailure(Exception):
    """Static diagnostic labels only. Never include input or response text."""


def check(ok: bool, label: str) -> None:
    if not ok:
        raise ProbeFailure(label)


def _asset_tool(label: str, argv: list[str]) -> bytes:
    """Report the failed step without exposing arbitrary tool output or user paths."""
    try:
        result = subprocess.run(argv, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                                stderr=subprocess.PIPE, timeout=30, check=False)
    except subprocess.TimeoutExpired as exc:
        raise ProbeFailure(f"{label}Timeout") from exc
    except OSError as exc:
        raise ProbeFailure(f"{label}OS{exc.errno}") from exc
    check(result.returncode == 0, f"{label}Exit{result.returncode}")
    return result.stdout


def _prepare_mac_copy(server: Path) -> None:
    # Match the Universal builder. -verify_arch consumes the remaining arguments,
    # so appending the binary after the architecture list is ambiguous.
    server.chmod(0o700)
    archs = _asset_tool("MacLipo", ["/usr/bin/lipo", "-archs", str(server)])
    check(sorted(archs.split()) == [b"arm64", b"x86_64"], "MacArchitectureMismatch")
    _asset_tool("MacAdHocSign", ["/usr/bin/codesign", "--force", "--sign", "-", str(server)])
    _asset_tool("MacVerify", ["/usr/bin/codesign", "--verify", "--strict", str(server)])
    print("MacProbeAssets=PASS Arch=arm64+x86_64 Sign=TEMP_COPY Verify=STRICT", flush=True)


def prepare_assets(args, work: Path) -> tuple[Path, Path]:
    root = runtime_lock.ROOT
    lock = runtime_lock.read_lock(root)
    pin = lock["model"]
    check(pin == stage_nagamochi.read_pin(root), "ModelPinChanged")
    server = work / ("llama-server.exe" if sys.platform == "win32" else "llama-server")
    if sys.platform == "win32":
        machine = os.environ.get("PROCESSOR_ARCHITEW6432", platform.machine()).lower()
        arch = {"amd64": "x64", "x86_64": "x64", "arm64": "arm64",
                "aarch64": "arm64"}.get(machine)
        check(arch is not None, "UnsupportedWindowsArchitecture")
        entry = lock["windows"][arch]
        source = args.server or root / entry["path"]
        model = (args.model or root / pin["windows_file"]).resolve()
        shutil.copyfile(source, server)
        check(runtime_lock.sha256_file(server) == entry["sha256"].upper()
              and runtime_lock.pe_machine(server).lower() == entry["pe_machine"].lower(),
              "WindowsBinaryIdentity")
    else:
        # The universal build output is unsigned until packaging. Only sign our
        # throwaway copy and require the sibling contract from that build.
        mac = root / "src/mac/installer/zenz_runtime"
        source = (args.server or mac / "llama-server").resolve()
        model = (args.model or source.parent / "models" / pin["file"]).resolve()
        manifest = source.with_name("BUILD-CONTRACT.txt")
        check(source.is_file() and manifest.is_file(), "MissingMacRuntimeOrContract")
        contract = {}
        for line in manifest.read_text("utf-8").splitlines():
            key, sep, value = line.partition("=")
            check(sep and key not in contract, "MalformedMacContract")
            contract[key] = value
        shutil.copyfile(source, server)
        required = {
            "llama_cpp_commit": lock["macos"]["upstream"]["commit"],
            "patched_llama_vocab_sha256": lock["macos"]["patched_vocab_sha256"],
            "patched_llama_server_main_sha256": lock["macos"]["patched_main_sha256"],
            "model_sha256": pin["sha256"],
            "universal_unsigned_sha256": runtime_lock.sha256_file(server),
            "builder_script_sha256": runtime_lock.sha256_file(mac / "build_universal_runtime.zsh"),
        }
        check(all(contract.get(k, "").lower() == v.lower() for k, v in required.items()),
              "MacBinaryIdentity")
        _prepare_mac_copy(server)
    check(model.is_file(), "MissingStagedModel")
    try:
        stage_nagamochi.verify(model, pin)
    except (ValueError, struct.error) as exc:
        raise ProbeFailure("ModelIdentity") from exc
    return server, model


class Client:
    def __init__(self, process, port, key):
        self.process = process
        self.port = port
        self.key = key
        self.deadline = time.monotonic() + 180

    def call(self, path, body=None):
        check(self.process.poll() is None, "ServerExited")
        left = self.deadline - time.monotonic()
        check(left > 0, "ProbeTimeout")
        conn = http.client.HTTPConnection(HOST, self.port, timeout=min(30, left))
        try:
            headers = {"Authorization": "Bearer " + self.key, "Content-Type": "application/json"}
            data = None if body is None else json.dumps(body).encode("utf-8")
            conn.request("GET" if data is None else "POST", path, data, headers)
            reply = conn.getresponse()
            if path == "/health" and reply.status == 503:
                return {}
            check(reply.status == 200, f"HTTP{reply.status}")
            decoded = json.loads(reply.read(1024 * 1024))
            check(isinstance(decoded, dict), "ExpectedSingleResponse")
            return decoded
        finally:
            conn.close()

    def ready(self, alias):
        while time.monotonic() < self.deadline:
            try:
                if self.call("/health").get("status") == "ok":
                    break
            except (ConnectionError, TimeoutError):
                pass
            time.sleep(0.15)
        else:
            raise ProbeFailure("StartupTimeout")
        props = self.call("/props")
        check(props.get("model_alias") == alias and props.get("total_slots") == 1,
              "UnexpectedServer")
        check(props.get("bos_token") == "<s>" and props.get("eos_token") == "</s>",
              "UnexpectedBoundaryTokens")

    def tokenize(self, text, special=False):
        result = self.call("/tokenize", {"content": text, "add_special": special,
                                         "parse_special": special})
        tokens = result.get("tokens")
        check(isinstance(tokens, list) and tokens and
              all(type(t) is int and t >= 0 for t in tokens), "MissingTokens")
        return tokens

    def generate(self, prompt, token_count):
        reply = self.call("/completion", {
            "prompt": prompt, "n_predict": 32, "temperature": 0.0, "top_k": 1,
            "top_p": 1.0, "stream": False, "cache_prompt": False, "stop": STOP,
        })
        check(reply.get("tokens_evaluated") == token_count and
              reply.get("truncated") is False, "UnexpectedPromptLength")
        output = reply.get("content")
        check(isinstance(output, str) and output.strip() and
              not any(c in output for c in STOP + ["\ufffd"]), "MalformedCompletion")
        return output


def exercise(client: Client) -> dict[str, bool]:
    # A history record has exactly one EOS. A confirmation stores only the
    # chosen surface. A correction also teaches the reading. Never append the
    # model's generated text to the subsequent test prompt.
    confirmation = "懇親会の出席者を確認しました。"
    correction = "\uee00カナエ\uee01佳苗"
    name = "\uee00カナエサン\uee01"
    verb = "\uee00ユメヲカナエル\uee01"
    # Check actual numeric boundaries, not parsing of literal "<s>" or
    # "</s>". Some GGUF exports mark their strings as normal text.
    history = [confirmation, EOS, correction, EOS]
    history_ids = client.tokenize(confirmation) + [EOS] + client.tokenize(correction) + [EOS]
    check(history_ids.count(EOS) == 2 and 2 not in history_ids, "ExtraBoundary")
    outcomes = {}
    for label, query, target in (("Name", name, "佳苗さん"), ("Verb", verb, "夢を叶える")):
        query_ids = client.tokenize(query)
        mixed = history + [query]
        expected = history_ids + query_ids
        check(client.tokenize(query, True) == query_ids and
              client.tokenize(mixed, True) == expected, "MixedPromptTokenMismatch")
        fresh = client.generate(query, len(query_ids))
        learned = client.generate(mixed, len(expected))
        # Compare both representations on the same binary and model. Report
        # linguistic effects separately from the wire-format checks.
        check(client.generate(expected, len(expected)) == learned, "TokenReplayMismatch")
        check(client.generate(query, len(query_ids)) == fresh, "FreshReplayMismatch")
        outcomes[label + "Fresh"] = fresh == target
        outcomes[label + "History"] = learned == target
        outcomes[label + "Changed"] = fresh != learned
    return outcomes


def run_probe(server: Path, model: Path, work: Path) -> dict[str, bool]:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as sock:
        sock.bind((HOST, 0))
        port = sock.getsockname()[1]
    alias = "mozkey-probe-" + secrets.token_hex(12)
    key = secrets.token_hex(32)
    key_file = work / "probe.key"
    with key_file.open("xb") as out:
        out.write(key.encode("ascii"))
    cmd = [
        str(server), "-m", str(model), "-c", "1024", "-t", "4", "--parallel", "1",
        "--cache-ram", "0", "--host", HOST,
        "--port", str(port), "--api-key-file", key_file.name, "--alias", alias,
        "--offline", "--no-webui", "--no-slots", "--log-disable",
    ]
    env = {k: v for k, v in os.environ.items()
           if not k.upper().startswith(("LLAMA_", "GGML_", "HF_", "DYLD_", "LD_"))}
    process = subprocess.Popen(cmd, cwd=work, env=env, **SILENT)
    try:
        client = Client(process, port, key)
        client.ready(alias)
        key_file.unlink()
        return exercise(client)
    finally:
        if process.poll() is None:
            process.terminate()
            try:
                process.wait(timeout=8)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait(timeout=8)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--server", type=Path, help="Locked Windows executable or macOS "
                        "unsigned universal llama-server beside its BUILD-CONTRACT.txt")
    parser.add_argument("--model", type=Path, help="Local GGUF matching the model lock")
    args = parser.parse_args()
    stage = "Platform"
    try:
        check(sys.platform in ("win32", "darwin"), "WindowsOrMacRequired")
        stage = "Assets"
        with tempfile.TemporaryDirectory(prefix="mozkey-ng-") as temp:
            work = Path(temp).resolve()
            server, model = prepare_assets(args, work)
            stage = "Inference"
            outcomes = run_probe(server, model, work)
    except (ProbeFailure, OSError, ValueError, KeyError, TypeError, struct.error,
            subprocess.SubprocessError, http.client.HTTPException) as exc:
        reason = str(exc) if isinstance(exc, ProbeFailure) else type(exc).__name__
        print(f"MOZKEY_NAGAMOCHI_PROBE=STOP Stage={stage} Reason={reason}")
        return 1
    print("MOZKEY_NAGAMOCHI_PROBE=PASS Assets=VERIFIED EOS=3 Mixed=PASS Replay=PASS")
    print("Quality=OBSERVATION " + " ".join(f"{k}={int(v)}" for k, v in outcomes.items()))
    return 0


if __name__ == "__main__":
    sys.exit(main())
