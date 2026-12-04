#ifndef GARNET_CONTROL_H
#define GARNET_CONTROL_H

#include "manifest.h"

enum garnet_operation {
    GARNET_HELLO = 1, GARNET_START, GARNET_STOP, GARNET_STATUS, GARNET_SHUTDOWN,
    GARNET_END_SESSION, GARNET_END_USER, GARNET_NEXT_EVENT,
    GARNET_REGISTER_SESSION, GARNET_CHECK_SESSION
};

enum garnet_state {
    GARNET_STOPPED, GARNET_STARTING, GARNET_READY, GARNET_STOPPING, GARNET_FAILED
};

enum garnet_result {
    GARNET_OK, GARNET_INVALID, GARNET_NOT_FOUND, GARNET_BUSY, GARNET_EVENT_GAP
};

enum { GARNET_VERSION = 3, GARNET_REQUEST_SIZE = 42, GARNET_REPLY_SIZE = 54 };

/* Request: version, operation, NUL-terminated service ID, UID and session ID
 * as unsigned 32-bit values in network byte order. Zero denotes system scope.
 * NEXT_EVENT uses bytes 34..41 as the last observed event sequence.
 * Reply: version, result, state, retry attempts, UID, session, sequence,
 * exit kind (0 none, 1 exit code, 2 signal), exit value, then service ID.
 * All multi-byte integers use network byte order. */
enum { GARNET_ID = 2, GARNET_UID = 34, GARNET_SESSION = 38 };
enum {
    GARNET_REPLY_UID = 4, GARNET_REPLY_SESSION = 8, GARNET_REPLY_SEQUENCE = 12,
    GARNET_REPLY_EXIT = 20, GARNET_REPLY_ID = 22
};

#endif
