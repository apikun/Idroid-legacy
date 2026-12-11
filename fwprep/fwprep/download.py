"""Firmware lookup and download.

Data source: the ipsw.me v4 JSON API (aggregator that publishes Apple's own
appldnld URLs plus published checksums). fwprep never invents a URL: if the
API is unreachable it fails and reports, rather than falling back to mirrors.

Strictness rules implemented here (project policy):
  * the resolved build/version/device must match the request exactly;
  * the download URL basename must contain the requested identifier, version
    and build (belt and braces against API weirdness);
  * the download is verified against the checksums the API publishes
    (sha256 / sha1 / md5 — computed incrementally while streaming);
  * interrupted downloads resume via HTTP Range and are re-verified.
"""

import hashlib
import json
import os
import sys
import time
import urllib.error
import urllib.request

from .errors import (
    ChecksumError,
    FirmwareLookupError,
    FirmwareNotFoundError,
    FirmwareMismatchError,
)

IPSW_ME_ENDPOINTS = (
    "https://api.ipsw.me/v4/device/{identifier}?type=ipsw",
    "https://ipsw.me/api/v4/device/{identifier}?type=ipsw",
)

USER_AGENT = "idroid-legacy-fwprep/0.7 (+https://github.com/Apikun/idroid-legacy)"

CHUNK = 1 << 20  # 1 MiB stream chunks


def _fetch_json(url, timeout=60):
    req = urllib.request.Request(url, headers={"User-Agent": USER_AGENT, "Accept": "application/json"})
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            return json.loads(r.read().decode("utf-8", "replace"))
    except urllib.error.HTTPError as e:
        raise FirmwareLookupError("ipsw.me API HTTP %d for %s" % (e.code, url)) from e
    except Exception as e:  # noqa: BLE001 - network layer, report anything
        raise FirmwareLookupError("ipsw.me API unreachable (%s)" % e) from e


def lookup_build(identifier, version, build, timeout=60):
    """Resolve the exact firmware. Returns a metadata dict; never a substitute."""
    last_error = None
    data = None
    for tpl in IPSW_ME_ENDPOINTS:
        url = tpl.format(identifier=identifier)
        try:
            data = _fetch_json(url, timeout=timeout)
            break
        except FirmwareLookupError as e:
            last_error = e
    if data is None:
        raise FirmwareLookupError(
            "no firmware metadata endpoint answered (%s); no download started, "
            "no mirror guessed" % last_error
        )

    seen_id = data.get("identifier")
    if seen_id is not None and str(seen_id) != identifier:
        raise FirmwareMismatchError(
            "API answered for %r while resolving %r" % (seen_id, identifier)
        )

    firmwares = data.get("firmwares") or data.get("builds") or []
    matches = [
        f for f in firmwares
        if str(f.get("buildid", "")).lower() == build.lower()
        and str(f.get("version", "")) == str(version)
    ]
    if not matches:
        available = sorted({str(f.get("buildid")) for f in firmwares if f.get("buildid")})
        raise FirmwareNotFoundError(
            "%s %s build %s is not in the ipsw.me catalog for %s "
            "(%d builds known, e.g. %s...)" % (identifier, version, build, identifier,
                                               len(available), ", ".join(available[:8]))
        )
    m = matches[0]
    url = m.get("url") or ""
    if not url:
        raise FirmwareNotFoundError("catalog entry for %s has no download URL" % build)

    basename = url.rsplit("/", 1)[-1]
    for token in (identifier, version, build):
        if token not in basename:
            raise FirmwareMismatchError(
                "download URL %r does not name the requested %s (refusing to "
                "download a different firmware)" % (basename, token)
            )

    return {
        "identifier": identifier,
        "version": version,
        "build": build,
        "url": url,
        "filesize": m.get("filesize"),
        "sha1": m.get("sha1sum"),
        "sha256": m.get("sha256sum"),
        "md5": m.get("md5sum"),
        "signed": bool(m.get("signed")),
        "releasedate": m.get("releasedate"),
    }


def _new_hashes():
    return {
        "sha256": hashlib.sha256(),
        "sha1": hashlib.sha1(),
        "md5": hashlib.md5(),
    }


def expected_path(cache_dir, meta):
    basename = meta["url"].rsplit("/", 1)[-1]
    return os.path.join(cache_dir, basename)


def download(url, dest, expected=None, resume=True, progress=True, timeout=120):
    """Stream `url` to `dest`, optionally resuming, then verify checksums.

    `expected` maps algorithm -> lowercase hex digest. Verification failure
    deletes the partial result and raises ChecksumError.
    """
    os.makedirs(os.path.dirname(os.path.abspath(dest)) or ".", exist_ok=True)
    have = os.path.getsize(dest) if (resume and os.path.exists(dest)) else 0

    req_headers = {"User-Agent": USER_AGENT}
    if have > 0:
        req_headers["Range"] = "bytes=%d-" % have

    req = urllib.request.Request(url, headers=req_headers)
    try:
        resp = urllib.request.urlopen(req, timeout=timeout)
    except urllib.error.HTTPError as e:
        if e.code == 416 and have > 0:
            # Range beyond EOF: treat the existing file as complete candidate.
            pass
        else:
            raise FirmwareLookupError("download HTTP %d for %s" % (e.code, url)) from e
    except Exception as e:  # noqa: BLE001
        raise FirmwareLookupError("download failed: %s" % e) from e
    else:
        # Verify the server actually honours Range (206) rather than
        # silently resending the whole file.
        if have > 0 and resp.status != 206:
            resp.close()
            have = 0
            req = urllib.request.Request(url, headers={"User-Agent": USER_AGENT})
            resp = urllib.request.urlopen(req, timeout=timeout)

        total = resp.headers.get("Content-Length")
        total = int(total) + have if total else None

        hashes = _new_hashes()
        written = 0
        mode = "ab" if have else "wb"
        last_report = 0.0
        with open(dest, mode) as out, resp:
            while True:
                chunk = resp.read(CHUNK)
                if not chunk:
                    break
                out.write(chunk)
                for h in hashes.values():
                    h.update(chunk)
                written += len(chunk)
                now = time.time()
                if progress and now - last_report >= 2.0:
                    _print_progress(have + written, total)
                    last_report = now
        if progress:
            _print_progress(have + written, total, final=True)

    return verify_file(dest, expected)


def verify_file(dest, expected=None):
    """Verify `dest` against `expected` checksums (algorithm -> hex).

    Verification of what we read is mandatory when metadata is available:
    a mismatch deletes the file rather than risking a corrupted archive.
    """
    if os.path.getsize(dest) == 0:
        raise ChecksumError("%s is empty" % dest)

    results = {}
    if expected:
        hashes = {k: v for k, v in _new_hashes().items() if k in expected}
        with open(dest, "rb") as f:
            while True:
                chunk = f.read(CHUNK)
                if not chunk:
                    break
                for h in hashes.values():
                    h.update(chunk)
        for algo, h in hashes.items():
            got = h.hexdigest()
            want = expected[algo].lower()
            results[algo] = {"expected": want, "actual": got, "ok": got == want}
            if got != want:
                os.unlink(dest)
                raise ChecksumError(
                    "%s mismatch for %s: expected %s, got %s (file deleted)"
                    % (algo, dest, want, got)
                )
    return {"dest": dest, "size": os.path.getsize(dest), "checksums": results}


def _print_progress(done, total, final=False):
    if total:
        pct = 100.0 * done / total
        sys.stdout.write("\r  %d / %d bytes (%.1f%%)%s" % (done, total, pct, "  \n" if final else ""))
    else:
        sys.stdout.write("\r  %d bytes%s" % (done, "  \n" if final else ""))
    sys.stdout.flush()
