# Test-only DiscUtils experiment

Compare the MIT-licensed LTRData.DiscUtils 1.0.91 managed library with
the native ISO-WCX virtual disk and FAT engines and QEMU. The exact
package version is pinned. No production C++, installer, updater, file
associations or release workflows are modified. The experiment neither
mounts images nor accesses physical devices. It uses generated fixtures
exclusively; its .NET executables are not distributed with WCX.

- Windows x86/x64 and Linux x64 managed jobs: fixed and dynamic VHD,
  VHDX and VDI, plus monolithic sparse VMDK. Whole logical SHA-256
  before and after writes crossing a block boundary and in sparse holes.
- NTFS format/create/replace/delete/reopen on GPT VHDX and MBR VHD,
  including Unicode paths and SHA-256 content verification.
- Independent Linux job: QEMU decodes DiscUtils-authored and edited
  images, while DiscUtils independently checks native FAT16 edits to
  QEMU-authored dynamic VHD and fixed VHDX. Compare extraction bytes and
  report three-run median process wall time (includes startup).
- Native AOT x86/x64 standalone executable feasibility jobs. A failed
  architecture is an experiment result, not a permission to weaken tests.
  A successful AOT executable does not establish that a Native AOT DLL
  can be safely unloaded from Total Commander or updated in place.

Not yet tested: differencing chains, dirty journals, NTFS alternate data
streams/ACLs, >4 GiB file payloads, 4K logical sectors, independent NTFS
filesystem readback, DLL unloading, Windows TC UI and production
performance. No additional format is thereby enabled in ISO-WCX.
Native dynamic VHDX editing remains outside the currently validated
native writer scope.

Upstream: https://github.com/LTRData/DiscUtils
Packages: https://www.nuget.org/packages/LTRData.DiscUtils/1.0.91

See the separate DiscUtils independent interoperability experiment CI
for actual results. Never interpret a queued or skipped job as PASS.
