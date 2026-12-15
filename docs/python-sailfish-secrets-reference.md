# Reference: Python and Sailfish Secrets in one application process

Felis Research Institute · 2026-12-15 · FelisTermostat 1.0.2
Copyright 2026 Michal Kasík (MiPal). Created with help from Klára (AI).
SPDX-License-Identifier: GPL-3.0-or-later

## Purpose and verified environment

This is a reusable design reference, not a standalone library or a general security certification. FelisTermostat uses PyOtherSide for its Python backend and a C++/Qt launcher. It accesses the native Sailfish Secrets API without an external helper executable, shell command, or application-defined D-Bus service.

The reference implementation was built for aarch64 with Sailfish SDK target 5.1.0.11, tested on Jolla Phone 2026 / Sailfish OS 5.2.0.22, with Python 3.11 and an EMOS GoSmart P56211 thermostat. The candidate 1.0.2-0.1 passed all 37 Python unit tests, including simulated Secrets failures, and the maintainer reported normal operation after migration on the real device. The device check confirmed a marker-only configuration file (0600) in a 0700 directory. Individual GUI actions were not separately logged in the supplied test output.

## Architecture

```text
QML / PyOtherSide (asynchronous Python calls)
               |
               v
Python worker: ctypes.CDLL(None)
               |
               v
exported C ABI in the same executable
               |
       QCoreApplication::postEvent
               |
               v
GUI thread: SecretBridge / SecretManager
               |
      native Sailfish Secrets requests
               |
               v
Sailfish Secrets daemon
```

The Python worker resolves the exported C symbol in its own process. It posts a job to the Qt GUI thread and waits on a condition variable. The native requests are asynchronous on that thread; there is no nested event loop on the worker or synchronous blocking of the GUI thread. The standard OS interaction path remains available for system authentication dialogs.

The implementation does use the normal Sailfish Secrets service IPC. It avoids adding another IPC interface of its own.

## Build and isolation

- Link `sailfishsecrets` using qmake/pkg-config and declare `pkgconfig(sailfishsecrets)` as a build requirement, with `sailfishsecretsdaemon` as a runtime requirement.
- Preserve the existing Sailjail organization and application names. Add only the required `Secrets` permission to existing permissions.
- Use `extern "C" Q_DECL_EXPORT` on a narrow bridge function, and `-Wl,--export-dynamic` for executable symbol resolution. Hidden visibility is retained for other symbols where supported.
- Keep PIE, NX, RELRO/NOW, FORTIFY and stack-protector-strong. Verify the generated Makefile as SDK flags can override earlier options.
- Use `readelf --dyn-syms -W` to verify the bridge symbol in the actual executable.

## Native bridge contract

The FelisTermostat ABI accepts only `read`, `store` and `delete`, on fixed slots `a` or `b`. Explicit input length, output capacity and output length are used; payloads are limited to 4096 bytes. Result codes: 0 success, 3 missing secret (read/delete), 4 error. Python checks the result and length before using data.

The bridge permits one pending job, rejects calls on the GUI thread, uses shared job ownership, and wakes waiting callers during shutdown. Native requests have a 25-second timer; worker waits are limited to 30 seconds. An ambiguous timeout disables subsequent operations for the current process rather than attempting an unsafe retry. A timed-out daemon request might still complete, so timeout is not proof of cancellation.

Secrets use `StandaloneDeviceLockSecret`, `OwnerOnlyMode`, `DeviceLockKeepUnlocked`, the SQLite storage plugin and OpenSSL encryption plugin. SystemInteraction delegates authentication to the OS. Use unique identifiers per app and consider a stricter unlock semantic for more sensitive applications.

## Transactional persistence and migration

The complete connection configuration (IP, device ID, LocalKey) is stored as a validated JSON payload in Secrets. The disk file contains only a schema and active slot marker, for example:

```json
{"schema": 1, "slot": "a"}
```

1. Acquire the application configuration lock and validate the existing marker or legacy file.
2. Select the inactive slot; never replace the active record in place.
3. Delete a stale inactive record, store the new payload and read it back; require exact equality.
4. Write a private temporary marker, fsync it, atomically replace the old file and fsync the parent directory.
5. Only then attempt to delete the retired encrypted slot. A cleanup error leaves an inactive slot for reclamation on the next save.

A missing active secret is an error, not permission to fall back to a stale slot or plaintext. Initial legacy migration uses the same transaction. Before marker replacement, failures leave the original configuration intact. If directory fsync fails after replacement, the marker may already have changed: do not claim that every reported save failure means nothing was committed. Both encrypted records are retained at that point.

## Security boundaries and reuse checklist

- A secret must still exist in application memory while used. Python bytes, Qt byte arrays and ctypes buffers are not guaranteed to be securely wiped; this is protection at rest and against unnecessary exposure, not against compromised in-process code or a privileged attacker.
- Existing credentials are not returned to QML; initial user entry still passes through QML. Do not log secret payloads, tokens or credential-bearing exceptions.
- `DeviceLockKeepUnlocked` does not mean authentication is required on every read. Review the intended lock behavior for each app.
- A legacy file replacement cannot guarantee physical flash erasure or removal of backups. A downgrade needs the original configuration details; remove temporary plaintext rollback copies after verification.
- Validate file ownership, permissions, regular-file type, size and schema. Test symlinks, oversized input and concurrent attempts.
- Re-test native thread lifetime, quit during a request, lock/unlock, authentication cancellation, delayed daemon responses, process interruption between transaction steps, cleanup failure and fresh installation on each new app. These cases are not all established by the current Python mock suite or the reported device smoke test.
- Do not copy the exported ABI unchanged into another application without reviewing the app identity, secret namespace, payload schema, allowed operations, device-lock semantics and rollback requirements.
- Keep the interface narrow; it is not an external credential-reading CLI.

## Reference implementation

Source snapshot: [616e7ed](https://github.com/MiPal666/FelisTermostat/commit/616e7ed5a1a9447da1a7b2ae9bac1f2c7e9af226).

- [Native Qt bridge](../src/main.cpp)
- [Python adapter and transactional migration](../python/felis_thermostat.py)
- [qmake settings](../harbour-felistermostat.pro)
- [RPM spec](../rpm/harbour-felistermostat.spec)
- [Sailjail permissions](../harbour-felistermostat.desktop)
- [Simulated regression tests](../tests/test_thermostat.py)

Run the Python tests with `PYTHONPATH=python python3 -B -m unittest discover -s tests -v`. The fake Secrets backend validates the Python transaction logic; it does not exercise the native Qt ABI or daemon. Verify those on a real Sailfish device launched normally under Sailjail.

This document is intentionally a repository reference, not part of the installed RPM.
