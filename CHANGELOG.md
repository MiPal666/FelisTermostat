# Changelog

## 1.0.2 · security maintenance

- Migrate local connection details to owner-only Sailfish Secrets with transactional read-back verification.
- Reject malformed temperatures, unsafe local destinations and off-step relative setpoint changes.
- Tighten config file validation, limits, locking and permissions; retain Sailjail with the required Secrets permission.
- Update cryptography/OpenSSL and urllib3; add PIE, RELRO/NOW and strong stack protection.
- Extend simulated regression tests for migration, failure handling and protocol validation. Candidate validation: 37/37 automated tests, successful migration under Sailjail and maintainer-confirmed normal operation on Jolla Phone 2026. Final RPM passed ELF checks and the maintainer confirmed the final smoke test.

## 1.0.1

- Previous published maintenance release.

## 1.0.0 · initial public release

- Added local Tuya LAN 3.4 control for the EMOS GoSmart P56211 on Sailfish OS.
- Added room and target temperatures, a temperature dial, heating and connection status, thermostat power and physical keypad lock.
- Added firmware operating mode selection for Auto, Temporary, Manual, Boost and Holiday.
- Added command confirmation, timeout feedback and a follow-up read after mode and power changes.
- Added first-run setup, connection verification and a live Sailfish home-screen cover.
- Included English and Czech and packaged the app for aarch64. The tested RPM is build 1.0.0-24.
