# FelisTermostat 1.0.2

Security maintenance release for Sailfish OS.

- Automatically migrate existing thermostat connection details to owner-only Sailfish Secrets; verify the new record before replacing the old configuration.
- Harden configuration permissions, input validation and Tuya LAN status handling.
- Update cryptography to 51.0.1 (OpenSSL 4.1.1 in the tested aarch64 wheel) and urllib3 to 2.8.1.
- Retain Sailjail isolation with Internet and Secrets permissions; strengthen executable hardening.
- Preserve the existing UI, local Tuya LAN 3.4 controls and home-screen cover.

The maintenance candidate passed 37 automated tests. Migration and normal operation were confirmed on Jolla Phone 2026 with EMOS GoSmart P56211. The final RPM passed ELF hardening checks and the maintainer confirmed the final smoke test.

Install `harbour-felistermostat-1.0.2-1.aarch64.rpm` using the usual RPM upgrade procedure. Keep your original connection details in a trusted secure location if a downgrade is needed: older versions cannot read the new Secrets configuration marker.

See [README.md](README.md) and [THIRD_PARTY.md](THIRD_PARTY.md) for setup and dependencies.
