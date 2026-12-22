"""Transfer one CI snapshot object through the runner's AWS CLI v2."""

import json
import os
import re
import subprocess
from dataclasses import dataclass
from pathlib import Path
from urllib.parse import urlsplit

from ao.portal.downloads import file_sha256

_BUCKET = "aobus-bazel-cache"
_MAX_BYTES = 4 * 1024**3


@dataclass(frozen=True, repr=False)
class Credentials:
    endpoint: str
    access_key_id: str
    secret_access_key: str


def credentials_from_env() -> Credentials | None:
    endpoint = os.getenv("R2_ENDPOINT", "")
    access_key = os.getenv("R2_ACCESS_KEY_ID", "")
    secret_key = os.getenv("R2_SECRET_ACCESS_KEY", "")
    if not (endpoint.strip() and access_key.strip() and secret_key.strip()):
        return None
    return Credentials(endpoint, access_key, secret_key)


def _origin(endpoint: str) -> str:
    try:
        parsed = urlsplit(endpoint if "://" in endpoint else f"https://{endpoint}")
        if (
            parsed.scheme == "https"
            and parsed.hostname
            and parsed.username is None
            and parsed.port != 0
            and parsed.path in ("", "/")
            and not parsed.query
            and not parsed.fragment
            and not re.search(r"[\s\\]", endpoint)
        ):
            return f"https://{parsed.netloc}"
    except ValueError:
        pass
    raise ValueError("R2_ENDPOINT must be an HTTPS origin")


def _environment(credentials: Credentials) -> dict[str, str]:
    inherited = ("PATH", "SYSTEMROOT", "HOME", "USERPROFILE", "TMPDIR", "TMP", "TEMP", "RUNNER_TRACKING_ID")
    return {name: os.environ[name] for name in inherited if name in os.environ} | {
        "AWS_CONFIG_FILE": os.devnull,
        "AWS_SHARED_CREDENTIALS_FILE": os.devnull,
        "AWS_EC2_METADATA_DISABLED": "true",
        "AWS_PAGER": "",
        "AWS_ENDPOINT_URL_S3": _origin(credentials.endpoint),
        "AWS_DEFAULT_REGION": "auto",
        "AWS_ACCESS_KEY_ID": credentials.access_key_id,
        "AWS_SECRET_ACCESS_KEY": credentials.secret_access_key,
        "AWS_REQUEST_CHECKSUM_CALCULATION": "WHEN_REQUIRED",
        "AWS_RESPONSE_CHECKSUM_VALIDATION": "WHEN_REQUIRED",
    }


def _aws(credentials: Credentials, *args: str) -> bytes | None:
    head = args[:2] == ("s3api", "head-object")
    try:
        result = subprocess.run(
            ["aws", *args],
            env=_environment(credentials),
            stdin=subprocess.DEVNULL,
            capture_output=True,
            timeout=60 if head else 900,
            check=False,
        )
    except subprocess.TimeoutExpired:
        raise OSError(f"AWS CLI {args[1]} timed out") from None
    except OSError:
        raise OSError("Could not run AWS CLI v2") from None
    if not result.returncode:
        return result.stdout
    if head and result.returncode == 254:
        try:
            error = json.loads(result.stderr)
        except ValueError, RecursionError:
            error = None
        if isinstance(error, dict) and error.get("Code") == "404":
            return None
    raise OSError(f"AWS CLI {args[1]} failed (exit {result.returncode})")


def _check_size(size: object) -> None:
    if type(size) is not int or not 0 < size <= _MAX_BYTES:
        raise ValueError("R2 snapshot size must be between 1 byte and 4 GiB")


def download(credentials: Credentials, key: str, destination: Path) -> str | None:
    """Return the verified SHA-256, or None if the object was missing."""
    head = _aws(credentials, "s3api", "head-object", "--bucket", _BUCKET, "--key", key, "--cli-error-format", "json")
    if head is None:
        return None
    try:
        info = json.loads(head)
        size = info["ContentLength"]
        digest = info["Metadata"]["sha256"]
    except ValueError, KeyError, TypeError, RecursionError:
        raise ValueError("Invalid R2 snapshot metadata") from None
    _check_size(size)
    if not isinstance(digest, str) or not re.fullmatch(r"[0-9a-f]{64}", digest):
        raise ValueError("Invalid R2 snapshot SHA-256 metadata")

    _aws(credentials, "s3", "cp", f"s3://{_BUCKET}/{key}", str(destination), "--only-show-errors")
    if destination.stat().st_size != size or file_sha256(destination) != digest:
        raise ValueError("R2 snapshot does not match its size or SHA-256 metadata")
    return digest


def upload(credentials: Credentials, key: str, source: Path) -> str:
    _check_size(source.stat().st_size)
    digest = file_sha256(source)
    _aws(
        credentials,
        "s3",
        "cp",
        str(source),
        f"s3://{_BUCKET}/{key}",
        "--metadata",
        f"sha256={digest}",
        "--only-show-errors",
    )
    return digest
