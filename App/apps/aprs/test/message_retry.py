#!/usr/bin/env python3
"""Host model of APRS MSG's three-attempt acknowledgement state."""
import pathlib
import re

SOURCE = pathlib.Path(__file__).resolve().parents[1] / "leaf_msg.c"
text = SOURCE.read_text()
API = SOURCE.parents[1] / "app_api.h"
RESIDENT = SOURCE.parents[2] / "app" / "aprs.c"


def define(name):
    match = re.search(r"^#define\s+" + name + r"\s+(\d+)u$", text, re.MULTILINE)
    assert match, name
    return int(match.group(1))


WAIT = define("ACK_WAIT_MS")
LIMIT = define("SEND_ATTEMPTS")


class Pending:
    def __init__(self):
        self.identifier = 1
        self.attempts = 0
        self.due = None

    def sent(self, now):
        self.attempts = min(LIMIT, self.attempts + 1)
        self.due = now + WAIT
        return self.identifier

    def timeout(self, now):
        assert self.due is not None and now >= self.due
        if self.attempts < LIMIT:
            return "SEND"
        self.finish()
        return "NO ACK"

    def finish(self):
        self.attempts = 0
        self.due = None
        self.identifier = self.identifier % 99 + 1


pending = Pending()
assert [pending.sent(0), pending.timeout(30000), pending.sent(30000),
        pending.timeout(60000), pending.sent(60000), pending.timeout(90000)] == \
       [1, "SEND", 1, "SEND", 1, "NO ACK"]
assert (pending.identifier, pending.attempts, pending.due) == (2, 0, None)

pending = Pending()
assert pending.sent(0) == 1
pending.finish()                         # matching ACK or user cancellation
assert (pending.identifier, pending.attempts, pending.due) == (2, 0, None)

pending.identifier = 99
pending.sent(0)
pending.finish()
assert pending.identifier == 1

# Keep ACK parsing in the resident decoder that already validates the direct
# addressee; duplicating APP_APRS_READ parsing in the leaf costs about 180 B.
assert "APP_APRS_ACK_ID" in text and "APP_APRS_READ" not in text
assert "APP_APRS_ACK_ID   = 9" in API.read_text()
assert "case APP_APRS_ACK_ID:" in RESIDENT.read_text()

print("APRS message retry: T0/T+30/T+60, NO ACK at T+90; "
      "resident ACK ID and cancel stop exact")
