#!/usr/bin/env python3
"""tools/https_roots.py: a Python without root certificates can still download.

SSL_CERT_FILE and SSL_CERT_DIR pointing nowhere give any Python the state of a
fresh python.org install on macOS: a verifying context with no root at all.
No network is used.
"""

import os
import subprocess
import sys
import tempfile
import unittest

_HERE = os.path.dirname(os.path.abspath(__file__))
_TOOLS = os.path.abspath(os.path.join(_HERE, '..', '..', 'tools'))
sys.path.insert(0, _TOOLS)

import https_roots  # noqa: E402

PROBE = ('import sys; sys.path.insert(0, sys.argv[1]); import ssl, https_roots;'
         'c = https_roots.https_context(tuple(sys.argv[2:]));'
         'print(c.cert_store_stats()["x509_ca"], c.verify_mode == ssl.CERT_REQUIRED, c.check_hostname)')


def probe(bundles, **env):
    out = subprocess.run([sys.executable, '-c', PROBE, _TOOLS, *bundles],
                         env={**os.environ, **env}, check=True,
                         capture_output=True, text=True).stdout.split()
    return int(out[0]), out[1] == 'True', out[2] == 'True'


@unittest.skipIf(sys.platform == 'win32', 'Windows reads its own certificate store')
class HttpsRoots(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.mkdtemp()
        self.none = {'SSL_CERT_FILE': os.path.join(self.dir, 'no.pem'),
                     'SSL_CERT_DIR': os.path.join(self.dir, 'no')}
        self.bundle = next((b for b in https_roots.SYSTEM_BUNDLES if os.path.isfile(b)), None)

    def test_without_roots_the_system_list_is_used(self):
        if not self.bundle:
            self.skipTest('no system bundle here')
        roots, verifies, names = probe([os.path.join(self.dir, 'absent.pem'), self.bundle], **self.none)
        self.assertGreater(roots, 0)
        self.assertTrue(verifies and names)

    def test_without_any_list_it_still_verifies(self):
        bare = subprocess.run([sys.executable, '-c', 'import ssl; print(ssl.create_default_context().'
                               'cert_store_stats()["x509_ca"])'], env={**os.environ, **self.none},
                              check=True, capture_output=True, text=True).stdout
        if int(bare):
            self.skipTest("this Python's TLS library always has the system roots (Apple's python3)")
        self.assertEqual(probe([], **self.none), (0, True, True))

    def test_a_python_with_roots_is_left_alone(self):
        if not self.bundle:
            self.skipTest('no system bundle here')
        env = {'SSL_CERT_FILE': self.bundle, 'SSL_CERT_DIR': self.none['SSL_CERT_DIR']}
        broken = os.path.join(self.dir, 'broken.pem')
        with open(broken, 'w') as f:
            f.write('not a certificate')
        self.assertEqual(probe([broken], **env)[1:], (True, True))


if __name__ == '__main__':
    unittest.main()
