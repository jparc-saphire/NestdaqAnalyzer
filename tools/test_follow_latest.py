import json
import os
from pathlib import Path
import signal
import socket
import subprocess
import tempfile
import time
import unittest


DEFAULT_MATRIX = '/e88/u/e88daq/work/e88daq/hul/mtx/param/v2/matrix2d_1bin.txt'


class FollowLatestTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix='nda latest test ')
        self.addCleanup(self.temp.cleanup)
        self.base = Path(self.temp.name)
        self.repo = Path(__file__).resolve().parents[1]
        self.script = self.repo / 'tools/follow-latest.sh'
        self.data = self.base / 'event data'
        self.data.mkdir()
        self.param = self.base / 'parameter index.txt'
        self.param.write_text('test index')
        self.matrix = self.base / 'matrix boundary.txt'
        self.matrix.write_text('test matrix')
        self.capture = self.base / 'arguments.jsonl'
        self.results = self.base / 'results'
        self.exe = self.base / 'fake analyzer'
        self.exe.write_text(
            '#!/usr/bin/env python3\n'
            'import json, os, signal, sys, time\n'
            'if "--help" in sys.argv:\n'
            '    print("--t1-sc-range --t1-mrpc-range --t1-bin-ns")\n'
            '    if os.environ.get("NDA_TEST_MATRIX_SUPPORT", "1") == "1":\n'
            '        print("--matrix2d-file")\n'
            '    sys.exit(0)\n'
            'signal.signal(signal.SIGTERM, lambda signum, frame: sys.exit(0))\n'
            'with open(os.environ["NDA_TEST_CAPTURE"], "a") as stream:\n'
            '    stream.write(json.dumps(sys.argv[1:]) + "\\n")\n'
            'while True:\n'
            '    time.sleep(0.1)\n')
        self.exe.chmod(0o755)
        with socket.socket() as sock:
            sock.bind(('127.0.0.1', 0))
            self.port = str(sock.getsockname()[1])
        self.env = dict(os.environ, NDA_REPO=str(self.repo), NDA_EXE=str(self.exe),
                        NDA_DATA_DIR=str(self.data), NDA_PARAM_INDEX=str(self.param),
                        NDA_OUTPUT_BASE=str(self.results), NDA_PORT=self.port,
                        NDA_MATRIX2D_FILE=str(self.matrix), NDA_TEST_MATRIX_SUPPORT='1',
                        NDA_TEST_CAPTURE=str(self.capture))

    def run_check(self):
        return subprocess.run(['bash', str(self.script), '--check'], env=self.env,
                              text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                              timeout=15)

    def write_run(self, run, timestamp, contents=b'run data'):
        path = self.data / f'run{run:06d}.dat'
        path.write_bytes(contents)
        os.utime(path, (timestamp, timestamp))
        return path

    def start(self):
        proc = subprocess.Popen(['bash', str(self.script)], env=self.env,
                                text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                start_new_session=True)
        self.addCleanup(self.stop, proc)
        return proc

    def stop(self, proc):
        if proc.poll() is None:
            proc.terminate()
        try:
            output, _ = proc.communicate(timeout=10)
        except subprocess.TimeoutExpired:
            os.killpg(proc.pid, signal.SIGKILL)
            output, _ = proc.communicate()
            self.fail('Latest-run launcher did not stop: ' + output)
        return proc.returncode, output

    def wait_captures(self, proc, count):
        deadline = time.monotonic() + 10
        while time.monotonic() < deadline:
            if proc.poll() is not None:
                self.fail('Latest-run launcher stopped early: ' + proc.communicate()[0])
            if self.capture.exists():
                lines = self.capture.read_text().splitlines()
                try:
                    captures = [json.loads(line) for line in lines]
                except json.JSONDecodeError:
                    captures = []
                if len(captures) >= count:
                    return captures
            time.sleep(0.05)
        self.fail('Analyzer did not start the expected runs')

    def test_boundary_survives_next_run(self):
        self.write_run(999999, 1000)
        current = self.write_run(108, 2000)
        self.write_run(109, 4000, contents=b'')
        (self.data / 'run000111_sc.dat').write_bytes(b'filtered data')
        proc = self.start()
        first = self.wait_captures(proc, 1)
        self.assertEqual(first[0][first[0].index('--input') + 1], str(current.resolve()))
        following = self.write_run(110, 3000)
        captures = self.wait_captures(proc, 2)
        self.assertEqual(len(captures), 2)
        self.assertEqual(captures[1][captures[1].index('--input') + 1], str(following.resolve()))
        for args in captures:
            self.assertEqual(args[args.index('--matrix2d-file') + 1], str(self.matrix))
            self.assertEqual(args[args.index('--http') + 1], 'http:127.0.0.1:' + self.port)
            for flag in ['--follow', '--keep-alive', '--allow-restart',
                         '--t1-sc-range', '--t1-mrpc-range', '--t1-bin-ns']:
                self.assertIn(flag, args)
        code, output = self.stop(proc)
        self.assertEqual(code, 0, output)
        reports = list(self.results.glob('*/report.json'))
        self.assertEqual(len(reports), 1)
        report = json.loads(reports[0].read_text())
        self.assertEqual(report['mode'], 'follow-new')
        self.assertEqual([run['run_number'] for run in report['runs']], [108, 110])

    def test_check_accepts_empty_data_without_starting(self):
        result = self.run_check()
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertIn('Configuration check passed', result.stdout)
        self.assertFalse(self.capture.exists())
        self.assertFalse(self.results.exists())

    def test_missing_boundary_and_unsupported_analyzer(self):
        self.matrix.unlink()
        result = self.run_check()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn(str(self.matrix), result.stdout)
        self.matrix.write_text('test matrix')
        self.env['NDA_TEST_MATRIX_SUPPORT'] = '0'
        result = self.run_check()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('matrix boundary', result.stdout)
        self.assertFalse(self.capture.exists())
        self.assertFalse(self.results.exists())

    def test_explicit_empty_disables_boundary(self):
        self.env['NDA_MATRIX2D_FILE'] = ''
        self.env['NDA_TEST_MATRIX_SUPPORT'] = '0'
        self.matrix.unlink()
        result = self.run_check()
        self.assertEqual(result.returncode, 0, result.stdout)
        self.write_run(108, 2000)
        proc = self.start()
        args = self.wait_captures(proc, 1)[0]
        self.assertNotIn('--matrix2d-file', args)
        code, output = self.stop(proc)
        self.assertEqual(code, 0, output)

    def test_unset_boundary_uses_server_default(self):
        self.env.pop('NDA_MATRIX2D_FILE')
        result = self.run_check()
        self.assertIn(DEFAULT_MATRIX, result.stdout)
        if Path(DEFAULT_MATRIX).is_file() and os.access(DEFAULT_MATRIX, os.R_OK):
            self.assertEqual(result.returncode, 0, result.stdout)
        else:
            self.assertNotEqual(result.returncode, 0)
        self.assertFalse(self.capture.exists())
        self.assertFalse(self.results.exists())


if __name__ == '__main__':
    unittest.main()
