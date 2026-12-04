import json
import os
from pathlib import Path
import socket
import subprocess
import tempfile
import unittest


class FollowRunTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix='nda run test ')
        self.addCleanup(self.temp.cleanup)
        self.base = Path(self.temp.name)
        self.repo = Path(__file__).resolve().parents[1]
        self.data = self.base / 'event data'
        self.data.mkdir()
        (self.data / 'run000108.dat').write_bytes(b'run 108')
        (self.data / 'run999999.dat').write_bytes(b'newest run')
        self.param = self.base / 'parameter index.txt'
        self.param.write_text('test index')
        self.capture = self.base / 'arguments.json'
        self.exe = self.base / 'fake analyzer'
        self.exe.write_text(
            '#!/usr/bin/env python3\n'
            'import json, os, sys\n'
            'from pathlib import Path\n'
            'Path(os.environ["NDA_TEST_CAPTURE"]).write_text(json.dumps(sys.argv[1:]))\n')
        self.exe.chmod(0o755)
        with socket.socket() as sock:
            sock.bind(('127.0.0.1', 0))
            self.port = str(sock.getsockname()[1])
        self.env = dict(os.environ, NDA_REPO=str(self.repo), NDA_EXE=str(self.exe),
                        NDA_DATA_DIR=str(self.data), NDA_PARAM_INDEX=str(self.param),
                        NDA_OUTPUT_BASE=str(self.base / 'results'), NDA_PORT=self.port,
                        NDA_SC_RANGE='-1000:1000', NDA_MRPC_RANGE='-1000:1000', NDA_BIN_NS='1',
                        NDA_MATRIX2D_FILE='',
                        NDA_TEST_CAPTURE=str(self.capture))

    def run_script(self, *args):
        return subprocess.run(['bash', str(self.repo / 'tools/follow-run.sh'), *args],
                              env=self.env, text=True, stdout=subprocess.PIPE,
                              stderr=subprocess.STDOUT, timeout=15)

    def test_selected_run_and_unique_outputs(self):
        for run in ['000108', '108']:
            result = self.run_script(run)
            self.assertEqual(result.returncode, 0, result.stdout)
            args = json.loads(self.capture.read_text())
            self.assertEqual(args[args.index('--input') + 1], str((self.data / 'run000108.dat').resolve()))
            self.assertEqual(args[args.index('--http') + 1], 'http:127.0.0.1:' + self.port)
            self.assertIn('--follow', args)
            self.assertIn('--keep-alive', args)
            self.assertIn('--allow-restart', args)
            self.assertEqual(args[args.index('--t1-sc-range') + 1], '-1000:1000')
        reports = list((self.base / 'results').glob('*/report.json'))
        self.assertEqual(len(reports), 2)
        for path in reports:
            report = json.loads(path.read_text())
            self.assertEqual(report['mode'], 'single')
            self.assertEqual([run['run_number'] for run in report['runs']], [108])

    def test_check_and_invalid_runs(self):
        result = self.run_script('108', '--check')
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertIn('Configuration check passed', result.stdout)
        self.assertFalse(self.capture.exists())
        self.assertFalse((self.base / 'results').exists())
        for args in [[], ['-1'], ['1000000'], ['1e2'], ['108', '--unknown'], ['108', '--check', 'extra']]:
            result = self.run_script(*args)
            self.assertEqual(result.returncode, 2, result.stdout)
        result = self.run_script('109', '--check')
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('Cannot read run file', result.stdout)

    def test_port_and_output_protection(self):
        with socket.socket() as sock:
            sock.bind(('127.0.0.1', int(self.port)))
            result = self.run_script('108', '--check')
            self.assertNotEqual(result.returncode, 0)
            self.assertIn('is in use', result.stdout)
        self.env['NDA_OUTPUT_BASE'] = str(self.data / 'results')
        result = self.run_script('108', '--check')
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('must not be inside the data directory', result.stdout)
        self.assertFalse(self.capture.exists())

    def test_invalid_display_range(self):
        self.env['NDA_SC_RANGE'] = 'nan:100'
        result = self.run_script('108', '--check')
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('Invalid T1 histogram configuration', result.stdout)
        self.assertFalse(self.capture.exists())

    def test_matrix_boundary_file(self):
        path = self.base / 'matrix boundary.txt'
        path.write_text('test matrix')
        self.env['NDA_MATRIX2D_FILE'] = str(path)
        result = self.run_script('108')
        self.assertEqual(result.returncode, 0, result.stdout)
        args = json.loads(self.capture.read_text())
        self.assertEqual(args[args.index('--matrix2d-file') + 1], str(path))
        path.unlink()
        result = self.run_script('108', '--check')
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('Missing matrix boundary file', result.stdout)


if __name__ == '__main__':
    unittest.main()
