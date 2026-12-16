# Weave

Weave shares one keyboard, mouse, and clipboard across trusted computers. Move
the pointer across a configured screen edge to control the other machine while
each computer keeps using its own display.

This repository is a stability-focused fork of Barrier. The current work
prioritizes deterministic input ownership, resilient Windows desktop changes,
bounded memory use, and isolation of file and clipboard traffic from control
input.

## Current capabilities

- Cross-screen mouse, keyboard, buttons, and wheel input.
- Text, image, and file clipboard exchange.
- A separate authenticated bulk channel for large clipboard and file payloads
  between current Weave peers.
- TLS transport with peer certificate trust.
- Windows service mode with desktop and session recovery.
- Linux/X11 raw-motion handling and multi-monitor geometry support.
- A GUI that may be hidden or minimized without stopping the data plane;
  explicit **Quit** stops it.

Use the same current Weave build on every peer. Weave accepts protocol 1.12
or newer in the 1.x series and negotiates up to 1.13. Protocol 1.12 provides
transactional input handoff and a connection-bound bulk channel. Protocol
1.13 adds the live, read-only device layout. Upgrade older Barrier peers
before switching the server to Weave.

## Pointer latency

Queued ordinary absolute pointer positions are coalesced to the latest position,
including in low-latency and nested-remote modes. A lone move is delivered
immediately: the client does not wait to fill a batch. Button/keyboard/wheel
boundaries flush the pending position; held-button drag paths retain every
coordinate. Immediate-mode relative input retains every delta. Lease revocation
and display-info gating prevent queued positions from being replayed after
ownership or display geometry changes.

This reduces replay of obsolete positions after a transport stall. It cannot
remove the delay before new input reaches the client.

## Displays with different resolutions

For a full edge, Weave maps the first and last visible pixels to the two
ends of the destination edge. The intervening positions scale proportionally.
On macOS, use the desktop dimensions shown by the operating system when
checking the mapping. A Retina panel may have twice as many hardware pixels
per axis as the pointer coordinate space.

The primary uses the output under the pointer on macOS and X11 when those
bounds are available. Returning along the same link at the same projected
height or width restores the original row or column. Moving along the edge
on the peer changes the return position. An inward offset helps prevent an
immediate reverse crossing. Custom edge intervals still refer to the virtual
desktop. A remote resolution change rescales the current position on both axes.

## Clipboard focus

In the server layout editor, open **Advanced** and enable **Only share
copies from the active device**. For an external configuration, add the
following line inside the existing global `section: options` block.

```text
    clipboardFollowFocus = true
```

Copy on the device you control, move to the receiving device, then paste.
Copying there makes its content available on the way back. On macOS and X11,
background clipboard changes are ignored while another device has control.
Highlighting text in X11 still allows local middle-click paste without
replacing an explicit copy on the other computer. Device exclusions and
the global sharing switch take precedence. Existing configurations retain
their previous behavior until the focus option is enabled.

The dashboard reports the running sharing policy. Recording local history
is a separate preference. Pausing history does not disable sharing.

## Release status

The default branch tracks development. For a public release, validate the
exact release commit and signed packages on Windows 10/11, Linux/X11 and
macOS. Include Windows UAC and secure desktop transitions, sleep and resume,
RDP session switching, installer upgrades, long-running use and cross-machine
transfers. See the [component inventory guide](doc/CANDIDATE_RELEASE_MANIFEST.md)
for checking build IDs and protocol versions.

## Security model

Run Weave only between machines you trust, preferably on a private LAN or
tailnet. Do not expose its ports directly to the public Internet.

Keep TLS enabled. Verify peer fingerprints before trusting a new device. The
Windows service accepts only authenticated local IPC peers and owns a bounded
replacement transaction for the foreground node. Large payloads have explicit
size, parser, queue, and archive extraction limits.

Security reports and reproducible defects belong in the
[issue tracker](https://github.com/zzt5678/barrier-enhanced/issues). Do not put
passwords, private keys, clipboard contents, or personal files in reports.

## Basic use

1. Install and start Weave on both computers.
2. Select **Server** on the computer whose keyboard and mouse you use.
3. Open **Configure server** and place the client screen on the correct edge.
4. Select **Client** on the other computer and enter the server address.
5. Confirm that the configured screen name exactly matches the client's name.
6. Start both sides and verify the TLS fingerprint prompt before trusting it.

Scroll Lock can intentionally prevent screen switching. If input does not
cross an edge, check topology, screen names, connection state, and Scroll Lock
before restarting either node.

## Build and test

Weave uses CMake, C++17, Qt 5, OpenSSL, and platform input libraries. A typical
Linux release build is:

```sh
cmake -S . -B build-release \
  -DCMAKE_BUILD_TYPE=Release \
  -DBARRIER_BUILD_GUI=ON \
  -DBARRIER_BUILD_TESTS=ON
cmake --build build-release -j2
ctest --test-dir build-release --output-on-failure
```

The executables are emitted under `build-release/bin` as `weave`, `weaves`,
`weavec`, and `weaved` where supported. Windows release evidence must come from
an MSVC build of the exact same source tree; copying binaries from a different
commit invalidates the result.

On Linux, the isolated tests use temporary Xvfb displays, fresh certificates
and a loopback port. They require Xvfb, xdotool, xclip, OpenSSL and Pillow.

```sh
python3 scripts/test_xvfb_smoke.py --bin-dir build-release/bin --clipboard-focus --file-mib 64 --cycles 30
for direction in left right up down; do
  python3 scripts/test_xvfb_smoke.py --bin-dir build-release/bin --mixed-resolution "$direction"
done
```

## Diagnostics

When reporting a fault, include:

- the full build ID from both peers;
- operating system, session type, and screen topology;
- whether the GUI, desktop mode, or Windows service mode was used;
- timestamps and the smallest reproducible sequence;
- sanitized logs from both sides.

Do not claim a disconnect or input failure is fixed from a single restart.
Repeat the relevant switch, clipboard, transfer, desktop-change, and idle/rejoin
scenario against the exact candidate build.

## Project links

- Repository: <https://github.com/zzt5678/barrier-enhanced>
- Issues: <https://github.com/zzt5678/barrier-enhanced/issues>
- Releases: <https://github.com/zzt5678/barrier-enhanced/releases>
- Architecture review: [`doc/WEAVE_SYSTEM_DESIGN_REVIEW.md`](doc/WEAVE_SYSTEM_DESIGN_REVIEW.md)

## Upstream and license

Weave is derived from Barrier, which was derived from Synergy. The existing
copyright notices and contributor history remain authoritative. The project is
distributed under GPL-2.0; see [`LICENSE`](LICENSE).
