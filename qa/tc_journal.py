"""Strict, non-GUI helpers for the real TC host acceptance journal."""
import json
import re


def read_completed_records(path):
    """Read a snapshot of newline-committed records; defer any in-flight tail."""
    try:
        raw = path.read_bytes()
    except FileNotFoundError:
        return []
    # The native logger appends a newline after each JSON object. Polling
    # while a record is being written must neither accept it nor fail the run.
    complete, separator, _ = raw.rpartition(b"\n")
    if not separator:
        return []
    records = []
    for line in complete.split(b"\n"):
        if not line.strip():
            continue
        value = json.loads(line)
        if not isinstance(value, dict):
            raise ValueError("Non-object record in operation journal")
        records.append(value)
    return records


def verified_open(records, expected_format, expected_build):
    """Reject wrong-version, wrong-format or failed open completions."""
    for event in records:
        if event.get("event") != "complete" or event.get("action") != "open":
            continue
        if (event.get("format") != expected_format or
                event.get("build") != expected_build):
            raise RuntimeError("Wrong WCX open identity: " + json.dumps(event))
        if event.get("code") != 0:
            raise RuntimeError("WCX open failed: " + json.dumps(event))
        return event
    return None


def validate_delete_confirmation(title, details, expected_relative):
    """Require an official TC single-file archive delete prompt and exact path."""
    captions = {title.strip().casefold(),
                details.split(" | ", 1)[0].strip().casefold()}
    if "total commander" not in captions:
        raise RuntimeError("Wrong deletion dialog caption: " + repr(title))
    matches = re.findall(
        r"Do you really want to remove the selected file (.+?) from archive\?",
        details, re.I)
    def normalized(value):
        return value.strip().strip('"').replace("/", "\\").casefold()
    if (len(matches) != 1 or not expected_relative or
            normalized(matches[0]) != normalized(expected_relative)):
        raise RuntimeError("Wrong or unrecognized archive deletion target: " + details)
