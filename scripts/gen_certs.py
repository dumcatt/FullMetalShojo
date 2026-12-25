#!/usr/bin/env python3
"""
gen_certs.py - Generate Windows XP-compatible MD5-signed NESYS certificates.

Windows XP Embedded rejects SHA-256 certificates and modern AES-256 PFX files.
This script generates:
  - root.key / root.cer / root.pfx (CN=Taito Arcade Machine CA, md5WithRSA)
  - cert.key / cert.cer / cert.pfx (CN=GC local server, md5WithRSA + NESYS SANs)

Validity: 2000-01-01 00:00:00Z .. 2049-12-31 23:59:59Z (works even if cabinet
CMOS battery is reset to 2002).
PFX encryption: PBE-SHA1-3DES + sha1 MAC, empty password (no OpenSSL legacy
provider required).
"""

from __future__ import annotations

import argparse
import shutil
import subprocess
import sys
from pathlib import Path

DOMAINS = [
    "cert.nesys.jp",
    "data.nesys.jp",
    "nesys.taito.co.jp",
    "fjm170920zero.nesica.net",
    "cert3.nesys.jp",
    "proxy.nesys.jp",
    "localhost",
]
IPS = ["127.0.0.1"]


def find_openssl(explicit: str | None) -> str:
    if explicit:
        return explicit
    found = shutil.which("openssl")
    if found:
        return found
    for candidate in (
        r"C:\Program Files\Git\usr\bin\openssl.exe",
        r"C:\Program Files (x86)\Git\usr\bin\openssl.exe",
    ):
        if Path(candidate).is_file():
            return candidate
    raise FileNotFoundError(
        "openssl not found in PATH. Install Git for Windows or pass --openssl <path>."
    )


def run_ossl(openssl: str, args: list[str]) -> str:
    proc = subprocess.run(
        [openssl, *args],
        capture_output=True,
        text=True,
    )
    if proc.returncode != 0:
        raise RuntimeError(
            f"openssl {' '.join(args)} failed ({proc.returncode}):\n"
            f"{proc.stdout}\n{proc.stderr}"
        )
    return proc.stdout


def main() -> int:
    ap = argparse.ArgumentParser(description="Generate XP-compatible MD5 NESYS certs.")
    ap.add_argument("--out-dir", type=Path, default=Path("dist/certs"),
                    help="Output directory (default: dist/certs)")
    ap.add_argument("--openssl", help="Explicit path to openssl binary")
    ap.add_argument("--extra-dns", action="append", default=[],
                    help="Additional DNS SAN entry (repeatable)")
    ap.add_argument("--extra-ip", action="append", default=[],
                    help="Additional IP SAN entry (repeatable)")
    args = ap.parse_args()

    openssl = find_openssl(args.openssl)
    out = args.out_dir.resolve()
    out.mkdir(parents=True, exist_ok=True)

    ver = run_ossl(openssl, ["version"]).strip()
    print(f"Using : {openssl} ({ver})")
    print(f"Output: {out}")

    root_key = out / "root.key"
    root_csr = out / "root.csr"
    root_cer = out / "root.cer"
    root_srl = out / "root.srl"
    root_ext = out / "root.ext.cnf"
    root_pfx = out / "root.pfx"

    cert_key = out / "cert.key"
    cert_csr = out / "cert.csr"
    cert_cer = out / "cert.cer"
    cert_ext = out / "cert.ext.cnf"
    cert_pfx = out / "cert.pfx"

    sans = [f"DNS:{d}" for d in DOMAINS + args.extra_dns] + [f"IP:{ip}" for ip in IPS + args.extra_ip]

    root_ext.write_text(
        "[v3_ca]\n"
        "subjectKeyIdentifier=hash\n"
        "authorityKeyIdentifier=keyid:always,issuer\n"
        "basicConstraints=critical,CA:TRUE\n"
        "keyUsage=critical,digitalSignature,keyCertSign,cRLSign\n",
        encoding="ascii",
    )

    cert_ext.write_text(
        "[v3_leaf]\n"
        "subjectKeyIdentifier=hash\n"
        "authorityKeyIdentifier=keyid,issuer\n"
        "basicConstraints=critical,CA:FALSE\n"
        "keyUsage=critical,digitalSignature,keyEncipherment\n"
        "extendedKeyUsage=serverAuth,clientAuth\n"
        f"subjectAltName={','.join(sans)}\n",
        encoding="ascii",
    )

    try:
        # 1. Root CA (2048-bit RSA, MD5, 2000-01-01 .. 2049-12-31)
        run_ossl(openssl, ["genrsa", "-out", str(root_key), "2048"])
        run_ossl(openssl, [
            "req", "-new", "-md5",
            "-key", str(root_key),
            "-subj", "/CN=Taito Arcade Machine CA",
            "-out", str(root_csr),
        ])
        run_ossl(openssl, [
            "x509", "-req", "-md5",
            "-in", str(root_csr),
            "-signkey", str(root_key),
            "-not_before", "20000101000000Z",
            "-not_after", "20491231235959Z",
            "-extfile", str(root_ext), "-extensions", "v3_ca",
            "-out", str(root_cer),
        ])

        # 2. Leaf server cert signed by Root CA (MD5, SANs)
        run_ossl(openssl, ["genrsa", "-out", str(cert_key), "2048"])
        run_ossl(openssl, [
            "req", "-new", "-md5",
            "-key", str(cert_key),
            "-subj", "/CN=GC local server",
            "-out", str(cert_csr),
        ])
        run_ossl(openssl, [
            "x509", "-req", "-md5",
            "-in", str(cert_csr),
            "-CA", str(root_cer),
            "-CAkey", str(root_key),
            "-CAcreateserial", "-CAserial", str(root_srl),
            "-not_before", "20000101000000Z",
            "-not_after", "20491231235959Z",
            "-extfile", str(cert_ext), "-extensions", "v3_leaf",
            "-out", str(cert_cer),
        ])

        # 3. Export XP-compatible PFX (3DES + SHA1 MAC, empty password)
        run_ossl(openssl, [
            "pkcs12", "-export",
            "-keypbe", "PBE-SHA1-3DES",
            "-certpbe", "PBE-SHA1-3DES",
            "-macalg", "sha1",
            "-in", str(root_cer),
            "-inkey", str(root_key),
            "-out", str(root_pfx),
            "-passout", "pass:",
        ])
        run_ossl(openssl, [
            "pkcs12", "-export",
            "-keypbe", "PBE-SHA1-3DES",
            "-certpbe", "PBE-SHA1-3DES",
            "-macalg", "sha1",
            "-in", str(cert_cer),
            "-inkey", str(cert_key),
            "-certfile", str(root_cer),
            "-out", str(cert_pfx),
            "-passout", "pass:",
        ])

        # 4. Verify output
        print("\n=== root.cer ===")
        print(run_ossl(openssl, [
            "x509", "-in", str(root_cer), "-noout",
            "-subject", "-issuer", "-dates", "-certopt", "no_header,no_version,no_serial,no_pubkey,no_sigdump",
        ]).strip())
        root_text = run_ossl(openssl, ["x509", "-in", str(root_cer), "-noout", "-text"])
        assert "md5WithRSAEncryption" in root_text, "root.cer is not md5WithRSAEncryption!"

        print("\n=== cert.cer ===")
        print(run_ossl(openssl, [
            "x509", "-in", str(cert_cer), "-noout",
            "-subject", "-issuer", "-dates", "-ext", "subjectAltName",
        ]).strip())
        cert_text = run_ossl(openssl, ["x509", "-in", str(cert_cer), "-noout", "-text"])
        assert "md5WithRSAEncryption" in cert_text, "cert.cer is not md5WithRSAEncryption!"

        # Quick PFX readability checks
        run_ossl(openssl, ["pkcs12", "-info", "-noout", "-in", str(root_pfx), "-passin", "pass:"])
        run_ossl(openssl, ["pkcs12", "-info", "-noout", "-in", str(cert_pfx), "-passin", "pass:"])
        print("\nOK: XP-compatible MD5 certificates and 3DES/SHA1 PFX files verified.")
    finally:
        for tmp in (root_csr, cert_csr, root_ext, cert_ext, root_srl):
            if tmp.exists():
                tmp.unlink()

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
