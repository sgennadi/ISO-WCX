# Fast WIM: local compatible library rebuild and release audit

The optional direct WIM backend is included in the **v0.21.3 Stable-channel candidate**; publication is not yet approved. ISO-WCX is BSD-3-Clause;
wimlib 1.14.5 library is LGPL-2.1-or-later according to the upstream release announcement:
https://wimlib.net/forums/viewtopic.php?p=2219

## Local source build with a modified compatible library

1. Obtain ISO-WCX source at the exact corresponding commit and the wimlib 1.14.5 source
   archive from https://wimlib.net/downloads/ . Preserve the license texts, source changes,
   and upstream build instructions. Compile the modified wimlib with a compatible ABI,
   architecture and exported functions. See the upstream archive for its build procedure.
2. Build ISO-WCX using Visual Studio 2026. Example for x64 from PowerShell:

```powershell
$hash = (Get-FileHash -LiteralPath 'C:\local\libwim-15.dll' -Algorithm SHA256).Hash
cmake -S . -B build-local -G "Visual Studio 18 2026" -A x64 -DISO_WCX_CXX_STANDARD=26 -DISO_WCX_RC_NUMBER=0 -DISO_WCX_BUILD_NUMBER=0 -DISO_WCX_EXPERIMENTAL_WIMLIB=ON -DISO_WCX_STABLE_WIMLIB=ON "-DISO_WCX_WIMLIB_INCLUDE_DIR=C:\local\wimlib\include" "-DISO_WCX_WIMLIB_CUSTOM_DLL_SHA256=$hash"
cmake --build build-local --config Release --parallel 2
Copy-Item -LiteralPath 'C:\local\libwim-15.dll' -Destination 'build-local\Release\ISO-WCX-libwim-x64.dll'
```

For Win32, use a separate build directory, -A Win32, a matching 32-bit DLL and the
name ISO-WCX-libwim-x86.dll. Use only a trusted DLL from your own build.
The custom hash is compiled in; no environment variable can bypass verification.
The normal upstream pins, absolute-path loading and protected file handle remain
in force. Missing or nonmatching libraries fall back to the native WIM engine.
A compatible ABI is necessary but is not proof that a modified library is safe;
run direct-engine, metadata, cancellation, rollback and DISM readback tests
on disposable copies before deployment. Do not relabel custom builds as official.

## Before distribution of a Stable package containing wimlib

- Confirm the actual corresponding source and license notices for both Windows DLLs,
  including any statically linked third-party dependencies and build inputs.
- Retain source, notices, and clear rebuild instructions; make the corresponding
  ISO-WCX source commit available. Document the applicable LGPL compliance route
  and confirm the replacement/rebuild mechanism is sufficient; a compile-time
  custom pin alone does not establish legal compliance.
- Check both real Total Commander architectures, WIM multi-index edits and rollback,
  installation/upgrade/uninstallation and the signed updater's exact package checks.
- Keep official packages on the tested upstream pins. Never allow a runtime setting
  to authorize an arbitrary DLL in an elevated Total Commander process.

The intended v0.21.3 installer includes the optional DLLs and corresponding upstream source. The complete corresponding ISO-WCX source is available under its BSD license from the exact release tag/commit at https://github.com/sgennadi/ISO-WCX . Modification, rebuilding and reverse engineering for debugging modifications to the library are permitted subject to applicable licenses. The offline signing and publication gate is unchanged. This document supports the compliance review; it is not legal approval.
