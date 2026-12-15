# SPDX-FileCopyrightText: 2026 Michal Kasík (MiPal)
# SPDX-License-Identifier: GPL-3.0-or-later

"""Asynchronous QML entry points called by PyOtherSide's worker."""

from contextlib import contextmanager
import fcntl
import ipaddress
import json
import logging
import os
from pathlib import Path
import stat
import sys
import tempfile
import time

from felis_thermostat_protocol import DeviceError, KEYPAD_LOCK_DP, MAX_TARGET, MIN_TARGET, MODES, TARGET_STEP, TuyaThermostat


def validate_config(data):
    if not isinstance(data, dict):
        raise DeviceError("configInvalid")
    address, device_id, key = (data.get(field) for field in ("ip", "id", "key"))
    if not isinstance(device_id, str) or not device_id.strip() or len(device_id) > 256:
        raise DeviceError("configId")
    if not isinstance(key, str) or len(key) != 16 or any(not 32 <= ord(ch) <= 126 for ch in key):
        raise DeviceError("configKey")
    try:
        if not isinstance(address, str):
            raise ValueError
        address = ipaddress.IPv4Address(address)
        if (not address.is_private or address.is_unspecified or address.is_loopback
                or address.is_multicast or address.is_reserved or address.packed[0] == 0):
            raise ValueError
    except ValueError:
        raise DeviceError("configAddress") from None
    return {"ip": str(address), "id": device_id, "key": key}


MAX_CONFIG_BYTES = 4096


@contextmanager
def locked_config(path):
    destination = Path(path)
    try:
        destination.parent.mkdir(mode=0o700, parents=True, exist_ok=True)
        info = destination.parent.stat(follow_symlinks=False)
        if not stat.S_ISDIR(info.st_mode) or info.st_uid != os.getuid():
            raise DeviceError("configPermissions")
        if stat.S_IMODE(info.st_mode) != 0o700:
            destination.parent.chmod(0o700)
        fd = os.open(destination.parent / ".credentials.lock",
                     os.O_CREAT | os.O_RDWR | os.O_NOFOLLOW | os.O_CLOEXEC | os.O_NONBLOCK, 0o600)
        try:
            info = os.fstat(fd)
            if (not stat.S_ISREG(info.st_mode) or info.st_uid != os.getuid()
                    or stat.S_IMODE(info.st_mode) != 0o600):
                raise DeviceError("configPermissions")
            fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
            yield destination
        finally:
            os.close(fd)
    except OSError:
        raise DeviceError("configSave") from None


def read_record(path):
    try:
        fd = os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_CLOEXEC | os.O_NONBLOCK)
        with os.fdopen(fd, "rb") as source:
            info = os.fstat(source.fileno())
            if (not stat.S_ISREG(info.st_mode) or info.st_uid != os.getuid()
                    or stat.S_IMODE(info.st_mode) != 0o600):
                raise DeviceError("configPermissions")
            payload = source.read(MAX_CONFIG_BYTES + 1)
            if len(payload) > MAX_CONFIG_BYTES:
                raise DeviceError("configInvalid")
            data = json.loads(payload)
    except FileNotFoundError:
        raise DeviceError("configMissing") from None
    except (OSError, ValueError, RecursionError):
        raise DeviceError("configInvalid") from None
    if isinstance(data, dict) and set(data) == {"schema", "slot"}:
        if type(data["schema"]) is int and data["schema"] == 1 and data["slot"] in ("a", "b"):
            return data
        raise DeviceError("configInvalid")
    try:
        return validate_config(data)
    except DeviceError:
        raise DeviceError("configInvalid") from None


def secret_call(operation, slot, payload=b""):
    if operation not in ("read", "store", "delete") or slot not in ("a", "b"):
        raise DeviceError("configSecrets")
    try:
        # Resolve the exported native bridge in this process only. No shell,
        # external helper, D-Bus CLI, or credentials in process arguments.
        import ctypes
        native = ctypes.CDLL(None).felis_thermostat_secret
        native.argtypes = [ctypes.c_char_p, ctypes.c_char_p, ctypes.c_char_p,
                           ctypes.c_int, ctypes.POINTER(ctypes.c_char), ctypes.c_int,
                           ctypes.POINTER(ctypes.c_int)]
        native.restype = ctypes.c_int
        output = ctypes.create_string_buffer(MAX_CONFIG_BYTES)
        length = ctypes.c_int()
        code = native(operation.encode("ascii"), slot.encode("ascii"), payload,
                      len(payload), output, len(output), ctypes.byref(length))
    except (ImportError, OSError, AttributeError, TypeError, ValueError):
        raise DeviceError("configSecrets") from None
    if code == 3 and operation in ("read", "delete"):
        return None
    if code != 0 or not 0 <= length.value <= MAX_CONFIG_BYTES:
        raise DeviceError("configSecrets")
    return output.raw[:length.value]


def read_secret(slot):
    payload = secret_call("read", slot)
    if not payload:
        raise DeviceError("configSecrets")
    try:
        return validate_config(json.loads(payload))
    except (ValueError, RecursionError, DeviceError):
        raise DeviceError("configSecrets") from None


def write_marker(destination, slot):
    temporary = None
    try:
        with tempfile.NamedTemporaryFile(mode="w", encoding="utf-8", dir=destination.parent,
                                         prefix=".thermostat-", delete=False) as output:
            temporary = Path(output.name)
            json.dump({"schema": 1, "slot": slot}, output)
            output.write("\n")
            output.flush()
            os.fsync(output.fileno())
        os.replace(temporary, destination)
        temporary = None
        fd = os.open(destination.parent, os.O_RDONLY | os.O_DIRECTORY | os.O_CLOEXEC)
        try:
            os.fsync(fd)
        finally:
            os.close(fd)
    except OSError:
        raise DeviceError("configSave") from None
    finally:
        if temporary is not None:
            try:
                temporary.unlink()
            except OSError:
                pass


def store_config(destination, config, previous_slot=None):
    slot = "b" if previous_slot == "a" else "a"
    payload = json.dumps(config, ensure_ascii=True, separators=(",", ":")).encode("utf-8")
    if len(payload) > MAX_CONFIG_BYTES:
        raise DeviceError("configInvalid")
    # Never overwrite the active record. A failed/interrupted transaction leaves
    # either the old pointer or the fully verified new pointer usable.
    secret_call("delete", slot)
    secret_call("store", slot, payload)
    if secret_call("read", slot) != payload:
        raise DeviceError("configSecrets")
    write_marker(destination, slot)
    # Once the pointer is durable, the previous encrypted slot may be retired.
    # A cleanup error cannot invalidate an already committed save. At most one
    # inactive slot remains, and it is reclaimed before the next save.
    try:
        secret_call("delete", "b" if slot == "a" else "a")
    except DeviceError:
        pass


def load_config(path):
    with locked_config(path) as destination:
        record = read_record(destination)
        if "slot" in record:
            return read_secret(record["slot"])
        # Legacy plaintext file remains intact until Secrets has been read
        # back and the non-secret pointer has been atomically committed.
        store_config(destination, record)
        return record


def connection_settings(path):
    """Return only the editable, non-secret fields of the saved connection."""
    try:
        config = load_config(path)
    except DeviceError as error:
        return {"settings": None, "error": str(error)}
    return {"settings": {"ip": config["ip"], "id": config["id"]}, "error": ""}


def validate_edit(address, device_id, key):
    if not isinstance(address, str) or not isinstance(device_id, str):
        raise DeviceError("configInvalid")
    if isinstance(key, str) and (len(key) != 16 or not key.isascii()):
        # Ignore surrounding clipboard whitespace without changing a valid key.
        key = key.strip()
    return validate_config({"ip": address.strip(), "id": device_id.strip(), "key": key})


def edited_config(path, address, device_id, key):
    if key == "":
        try:
            key = load_config(path)["key"]
        except DeviceError as error:
            if str(error) == "configMissing":
                raise DeviceError("configKey") from None
            raise
    return validate_edit(address, device_id, key)


def verify_connection(path, address, device_id, key):
    try:
        transport_for(edited_config(path, address, device_id, key)).read()
    except DeviceError as error:
        return {"error": str(error)}
    return {"error": ""}


def save_connection(path, address, device_id, key):
    try:
        with locked_config(path) as destination:
            try:
                record = read_record(destination)
            except DeviceError as error:
                if str(error) != "configMissing":
                    raise
                record = {}
            previous_slot = record.get("slot")
            if key == "":
                if previous_slot:
                    key = read_secret(previous_slot)["key"]
                elif record:
                    key = record["key"]
            config = validate_edit(address, device_id, key)
            store_config(destination, config, previous_slot)
    except DeviceError as error:
        return {"error": str(error)}
    return {"error": ""}


def make_transport(config_path):
    return transport_for(load_config(config_path))


def transport_for(config):
    # This interpreter is private to the application process. Native wheels
    # live in the RPM's own data directory alongside the backend.
    vendor = str(Path(__file__).resolve().parent.parent / "vendor")
    if vendor not in sys.path:
        sys.path.insert(0, vendor)
    # TinyTuya debug and error logs can contain raw Tuya payloads or keys.
    logging.disable(logging.CRITICAL)
    try:
        from tinytuya import Device
    except Exception:
        raise DeviceError("dependency") from None
    return TuyaThermostat(Device, config)


def refresh(config_path):
    try:
        return {"state": make_transport(config_path).read(), "error": ""}
    except DeviceError as error:
        return {"state": None, "error": str(error)}


def change(config_path, command, confirmation_timeout=None):
    deadline = None if confirmation_timeout is None else time.monotonic() + confirmation_timeout
    try:
        transport = make_transport(config_path)
        before = transport.read()
    except DeviceError as error:
        return {"state": None, "error": str(error)}

    if command in ("increase", "decrease"):
        step = TARGET_STEP if command == "increase" else -TARGET_STEP
        dp, field, value = 16, "target", before["target"] + step
        if not MIN_TARGET <= value <= MAX_TARGET or (value - MIN_TARGET) % TARGET_STEP:
            return {"state": before, "error": "range"}
    elif isinstance(command, str) and command.startswith("target:"):
        try:
            value = int(command[len("target:"):])
        except ValueError:
            return {"state": before, "error": "range"}
        if not MIN_TARGET <= value <= MAX_TARGET or (value - MIN_TARGET) % TARGET_STEP:
            return {"state": before, "error": "range"}
        dp, field = 16, "target"
    elif isinstance(command, str) and command in MODES:
        dp, field, value = 2, "mode", command
    elif command in ("on", "off"):
        dp, field, value = 1, "powered", command == "on"
    elif command in ("lock", "unlock"):
        dp, field, value = KEYPAD_LOCK_DP, "keypadLocked", command == "lock"
        if field not in before:
            return {"state": before, "error": "keypadLockUnknown"}
    else:
        return {"state": before, "error": "command"}

    if deadline is not None and time.monotonic() >= deadline:
        return {"state": before, "error": "writeUnconfirmed"}
    if value == before[field]:
        return {"state": before, "error": ""}
    try:
        transport.write(dp, value)
    except Exception:
        # A failed reply may mean the device applied the write anyway.
        pass
    needs_followup = deadline is not None and field in ("mode", "powered")
    result = {"state": before, "error": "writeUnconfirmed"}
    while deadline is None or time.monotonic() < deadline:
        try:
            after = transport.read()
        except DeviceError as error:
            result = {"state": None, "error": str(error), "writeUnconfirmed": True}
        else:
            if deadline is not None and time.monotonic() >= deadline:
                break
            if after.get(field) == value:
                if not needs_followup:
                    return {"state": after, "error": ""}
                # The setpoint and relay state can lag behind a mode or power change.
                needs_followup = False
            result = {"state": after, "error": "writeUnconfirmed"}
        if deadline is None:
            break
        time.sleep(max(0, min(0.25, deadline - time.monotonic())))
    return result
