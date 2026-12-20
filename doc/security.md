# Upstream security reports

[v1.9.0-sdl.3](https://github.com/gzivdo/rdesktop-sdl/releases/tag/v1.9.0-sdl.3) is the first release of this fork to include the [bitmap decoder and cache fixes](https://github.com/gzivdo/rdesktop-sdl/commit/866be3e46e024bc44a50530c22864498b8ebeec0) listed below. The linked Debian tracker entries describe the upstream package.

The [upstream maintenance notice](https://github.com/rdesktop/rdesktop/commit/f8a478568bc61ad4652739440cac409da1913474) is dated May 16, 2026. It gives no list of affected components. Some of the following reports appeared later. This page records the scope of the fixes in the SDL fork.

| Report | Changes in this fork |
|---|---|
| [CVE-2026-112277](https://security-tracker.debian.org/tracker/CVE-2026-112277) | The 32-bit bitmap decoder checks the input remaining in each colour plane, bounds each run to the current row and rejects a run that makes no progress. |
| [CVE-2026-112278](https://security-tracker.debian.org/tracker/CVE-2026-112278) and [CVE-2026-112279](https://security-tracker.debian.org/tracker/CVE-2026-112279) | Both bitmap cache formats check dimensions, depth and payload size. A secondary order reader can only consume bytes belonging to its own order. Some checks were already present in the SDL frontend and now apply to both clients. |
| [Bitmap and MPPC changes from Petr Sumbera, PR 437](https://github.com/rdesktop/rdesktop/pull/437) | Adapted the input checks for the optimized RLE decoder, limited rectangles to their declared lengths, checked MPPC copies against the selected history size and preserved header offsets when resizing streams. |
| [Redirected drive rename, issue 440](https://github.com/rdesktop/rdesktop/issues/440) | With drive redirection enabled, renames resolve both parent directories under the configured root using directory handles. The client rejects parent traversal and symlinks in intermediate components. Subsequent requests use the updated path. |
| [Local control and device handling, PR 430](https://github.com/rdesktop/rdesktop/pull/430) | The classic SeamlessRDP control client rejects overlong socket paths and incomplete replies and closes the socket once. Both builds bound printer names and mount table strings. |

## Checks and limitations

Run `make check-sdl` to exercise the parser checks and temporary drive redirection tests in [tests/bounds.c](../tests/bounds.c), followed by the SDL tests. The Ubuntu package builds run these checks and `make check-latency`.

The client can still end a session when a server sends invalid data. The rename changes cover the reported rename operation. They do not provide a sandbox for all filesystem operations. Redirect only a dedicated directory and avoid links to sensitive data. Use trusted servers and leave automatic certificate acceptance disabled when identity verification matters.

These fixes cover specific published reports. The project has not undergone a full security audit.
