"""One HTTPS context for every download of the setup.

The python.org installer for macOS ships an OpenSSL that looks for its root
certificates in a file which exists only once the user has run "Install
Certificates.command". Until then every urlopen() fails with
CERTIFICATE_VERIFY_FAILED, and a player's build ends without its overlay
toolchain although it reports success.

https_context() keeps verification on. It only gives such a Python the
certificate list the system already has.
"""

import os
import ssl

SYSTEM_BUNDLES = (
    '/etc/ssl/cert.pem',                    # macOS, BSD, Alpine
    '/etc/ssl/certs/ca-certificates.crt',   # Debian, Ubuntu, Arch
    '/etc/pki/tls/certs/ca-bundle.crt',     # Fedora, RHEL
)


def https_context(bundles=SYSTEM_BUNDLES):
    """A verifying context, with the system's roots when Python has none."""
    context = ssl.create_default_context()
    paths = ssl.get_default_verify_paths()
    # capath roots load on demand and are not counted, so a directory is enough.
    if paths.cafile or paths.capath or context.cert_store_stats()['x509_ca']:
        return context
    for bundle in bundles:
        if os.path.isfile(bundle):
            context.load_verify_locations(cafile=bundle)
            break
    return context
