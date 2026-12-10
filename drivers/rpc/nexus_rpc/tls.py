"""The trust every HTTPS request of the drivers' own is verified against (Cloud Code's quota and usage, a harness's
vendor program): one SSLContext, verifying the certificate chain and the host name, always.

Python's own trust is used when it has one: a Homebrew or Linux Python's OpenSSL names a CA file or directory, and
SSL_CERT_FILE or SSL_CERT_DIR name one when set. The python.org macOS framework Python (the policy runtime on the
Studio) has none of its own until its "Install Certificates" step is run, so every request failed with "unable to get
local issuer certificate" (the Antigravity usage lookup, 2026-12-09). Then the trust is, in order: certifi's bundle
when it is installed; macOS's own system roots (the SystemRootCertificates keychain, read with /usr/bin/security);
macOS's /etc/ssl/cert.pem. Verification is never turned off: with none of these, the context stays Python's, and the
request fails with its own certificate error, as before.
"""

import os
import ssl
import subprocess
import sys
import threading

_MAC_ROOTS = "/System/Library/Keychains/SystemRootCertificates.keychain"
_MAC_SECURITY = "/usr/bin/security"
_MAC_BUNDLE = "/etc/ssl/cert.pem"
_lock = threading.Lock()
_made = None


def _has_roots(ctx):
    """Whether Python's own default trust gave `ctx` anything to verify against: CA certificates loaded from a file,
    or a CA directory with entries (OpenSSL reads a directory's certificates only as it needs them)."""
    if ctx.cert_store_stats().get("x509_ca", 0) > 0:
        return True
    capath = ssl.get_default_verify_paths().capath
    try:
        return bool(capath) and os.path.isdir(capath) and any(os.scandir(capath))
    except OSError:
        return False


def _certifi():
    try:
        import certifi
    except ImportError:
        return None
    where = certifi.where()
    return where if isinstance(where, str) and os.path.isfile(where) else None


def _mac_roots(run=subprocess.run):
    """macOS's system root certificates as PEM text, or None."""
    if not (os.path.isfile(_MAC_SECURITY) and os.path.isfile(_MAC_ROOTS)):
        return None
    try:
        done = run([_MAC_SECURITY, "find-certificate", "-a", "-p", _MAC_ROOTS], capture_output=True, timeout=20,
                   check=False, env={"PATH": "/usr/bin:/bin"})
    except (OSError, subprocess.SubprocessError):
        return None
    pem = done.stdout.decode("ascii", "ignore") if done.returncode == 0 else ""
    return pem if "-----BEGIN CERTIFICATE-----" in pem else None


def make_context(*, platform=None, certifi_bundle=_certifi, mac_roots=_mac_roots, mac_bundle=_MAC_BUNDLE):
    """A fresh verifying client context (the parameters are for tests)."""
    ctx = ssl.create_default_context(ssl.Purpose.SERVER_AUTH)
    if _has_roots(ctx):
        return ctx
    bundle = certifi_bundle()
    if bundle:
        ctx.load_verify_locations(cafile=bundle)
        return ctx
    if (platform or sys.platform) == "darwin":
        pem = mac_roots()
        if pem:
            try:
                ctx.load_verify_locations(cadata=pem)
                return ctx
            except (ssl.SSLError, ValueError):
                pass
        if mac_bundle and os.path.isfile(mac_bundle):
            try:
                ctx.load_verify_locations(cafile=mac_bundle)
            except (ssl.SSLError, OSError):
                pass
    return ctx


def context():
    """The one verifying context of this process, made once."""
    global _made
    with _lock:
        if _made is None:
            _made = make_context()
        return _made
