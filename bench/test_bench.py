"""Negative admission tests; small inputs never qualify as benchmark results."""

import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

BENCH = sys.argv.pop(1)


class BenchmarkAdmissionTests(unittest.TestCase):
    def test_help_and_usage_without_input(self):
        for arguments, status, stream in [
            (["--help"], 0, "stdout"),
            ([], 2, "stderr"),
            (["unknown-command"], 2, "stderr"),
        ]:
            with self.subTest(arguments=arguments):
                run = subprocess.run([BENCH, *arguments], capture_output=True,
                                     text=True, check=False, timeout=10)
                self.assertEqual(run.returncode, status)
                usage = getattr(run, stream)
                for command in (
                    "contract",
                    "verify INPUT KEY...",
                    "measure jparser|simdjson INPUT ORACLE_SHA SIGNATURE KEY...",
                    "--help",
                ):
                    self.assertIn(command, usage)
                self.assertEqual(run.stderr if stream == "stdout" else run.stdout, "")
                self.assertNotIn("cannot open/seek input", usage)

    def test_shared_batch_and_pool_contract(self):
        run = subprocess.run([BENCH, "contract"], capture_output=True,
                             text=True, check=False, timeout=10)
        self.assertEqual(run.returncode, 0)
        contract = json.loads(run.stdout)
        self.assertEqual(contract["batch_rows"], 1024)
        self.assertEqual(contract["batch_bytes"], 16 * 1024 * 1024)
        self.assertEqual(contract["input_owner_budget_bytes"], 8 * 1024**3)
        self.assertEqual(contract["scratch_pool_limit_bytes"], 32 * 1024 * 1024)
        self.assertEqual(contract["reference_parser_lifetime"], "batch")
        self.assertFalse(contract["batch_payload_copy"])
        self.assertEqual(contract["hit_capacity"], 4096)
        self.assertEqual(contract["warmup_passes"], 1)
        self.assertEqual(contract["measured_passes"], 1)

    def test_rejects_small_input_before_producing_metrics(self):
        with tempfile.TemporaryDirectory() as directory:
            source = Path(directory) / "small.jsonl"
            source.write_bytes(b'{"a":1}\n')
            for arguments in [
                ["verify", str(source), "a"],
                ["measure", "jparser", str(source), "1" * 64, "0" * 16, "a"],
                ["measure", "simdjson", str(source), "1" * 64, "0" * 16, "a"],
            ]:
                with self.subTest(arguments=arguments):
                    run = subprocess.run([BENCH, *arguments], capture_output=True,
                                         text=True, check=False, timeout=10)
                    self.assertEqual(run.returncode, 2)
                    self.assertIn("500 MiB of actual payload", run.stderr)
                    self.assertEqual(run.stdout, "")

    def test_rejects_invalid_control_arguments(self):
        hex_error = "oracle SHA and execution signature must be lowercase hex"
        cases = [
            ([], "usage:"),
            (["measure", "unknown", "/absent", "1" * 64, "0" * 16, "a"],
             "unknown backend"),
            (["verify", "/absent", *(f"key_{i}" for i in range(65))],
             "at most 64 query keys"),
            (["verify", "/absent", "a", "a"], "invalid key plan"),
        ]
        for backend in ("jparser", "simdjson"):
            for sha, signature in [
                ("bad", "0" * 16), ("A" * 64, "0" * 16),
                ("1" * 64, "bad"), ("1" * 64, "A" * 16),
            ]:
                cases.append((["measure", backend, "/absent", sha, signature, "a"],
                              hex_error))
        for arguments, diagnostic in cases:
            with self.subTest(arguments=arguments):
                run = subprocess.run([BENCH, *arguments], capture_output=True,
                                     text=True, check=False, timeout=10)
                self.assertEqual(run.returncode, 2)
                self.assertEqual(run.stdout, "")
                self.assertIn("jparser benchmark: " + diagnostic, run.stderr)
                self.assertNotIn("cannot open/seek input", run.stderr)


if __name__ == "__main__":
    unittest.main()
