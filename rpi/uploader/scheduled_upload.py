"""Request a scheduled upload from the uploader API on this Pi."""

import sys

import httpx

from config import load_settings


def main(*, transport: httpx.BaseTransport | None = None) -> int:
    try:
        settings = load_settings()
    except (OSError, ValueError) as exc:
        print(f"Could not load uploader configuration: {exc}", file=sys.stderr)
        return 1

    try:
        with httpx.Client(
            headers={"Authorization": f"Bearer {settings.token}"},
            timeout=httpx.Timeout(settings.timeout_seconds + 15, connect=2),
            trust_env=False,
            follow_redirects=False,
            # Allow the API time to bind on boot. Only connection failures are retried.
            transport=transport if transport is not None else httpx.HTTPTransport(retries=6),
        ) as client:
            response = client.post("http://127.0.0.1:8081/upload")
    except httpx.RequestError as exc:
        print(f"No response from the local uploader API ({type(exc).__name__}).", file=sys.stderr)
        return 1

    if response.status_code == 409:
        print("An upload is already running; skipping the scheduled request.")
        return 0
    if response.status_code != 200:
        print(f"Scheduled upload failed (HTTP {response.status_code}).", file=sys.stderr)
        return 1

    try:
        body = response.json()
        uploaded = body["uploaded"]
        if type(uploaded) is not int or uploaded < 0:
            raise ValueError
    except (ValueError, KeyError, TypeError):
        print("The local uploader API returned an invalid upload count.", file=sys.stderr)
        return 1

    print(f"Scheduled upload completed: {uploaded} readings uploaded.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
