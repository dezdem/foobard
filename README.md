# foobard

**foobard** is a Linux-side daemon which, when combined with `foo_mpris`, adds [MPRIS](https://specifications.freedesktop.org/mpris-spec/latest/) support to [foobar2000](https://www.foobar2000.org/) running under [Wine](https://www.winehq.org/).

This repository is a fork of the original [foobard project](https://git.sr.ht/~dropbear/foobard), with additional improvements to the MPRIS bridge, metadata handling, album artwork, and volume control.

## How it works

The project consists of two components:

- **foo_mpris** — A foobar2000 component written in C++ which communicates with the player through its SDK. It exposes player state, metadata, playback controls, seeking, and volume information.
- **foobard** — A Linux-side daemon written in C99 which communicates with `foo_mpris` and exposes its functionality over D-Bus using [sd-bus](https://www.freedesktop.org/software/systemd/man/latest/sd-bus.html).

Communication between the two components is performed through Unix sockets, with packets encoded in [UBJSON](https://ubjson.org/).

### Fork improvements

This fork extends the original implementation with:

- Album artwork retrieval and caching, exposed through MPRIS metadata.
- Improved track identification and metadata handling.
- Playback event notifications through a dedicated event socket.
- MPRIS volume control, including volume change notifications.
- Additional error handling and robustness improvements.

## Building

### foobard

Building the Linux daemon requires a C compiler, GNU Make, and `libsystemd`.

Run:

```bash
make
```

The executable is generated at:

```text
build/foobard
```

### Build procedure acknowledgements

The Linux-based Windows DLL build procedure is based on the work of **[winfr34k](https://gist.github.com/winfr34k/a0109ec25154a473908ef219976917bb)**.

Their original guide demonstrated how to build `foo_mpris` for Windows x86 and x64 using a Debian container, Clang, and MSVC installed through `msvc-wine`.

The procedure documented in this repository has been adapted and extended to support this fork, including a separate source checkout, reproducible build steps, and additional compatibility workarounds.

### foo_mpris

The Windows component can be built on Linux using Docker, MSVC headers and libraries, and Clang.

A complete, tested build procedure is documented here:

- [Building foo_mpris with Docker](docs/building.md)

The resulting DLL is:

```text
foo_mpris/build/foo_mpris.dll
```

Install it into your foobar2000 component directory:

```text
%APPDATA%\foobar2000\user-components-x64\foo_mpris\
```

or, for a portable installation:

```text
foobar2000\profile\user-components-x64\foo_mpris\
```

## Running foobard

The daemon can be launched manually:

```bash
./build/foobard
```

A systemd user service is also provided:

```bash
mkdir -p ~/.config/systemd/user
cp systemd/foobard.service ~/.config/systemd/user/

systemctl --user daemon-reload
systemctl --user enable --now foobard.service
```

See [systemd service documentation](docs/systemd.md) for configuration and management instructions.

## Upstream

The original project is maintained at:

<https://git.sr.ht/~dropbear/foobard>

This repository maintains additional modifications on top of the original project. Upstream changes may be incorporated periodically.

## Acknowledgements

This fork were developed with assistance from **[OpenAI ChatGPT](https://chatgpt.com/)**, including code implementation, debugging, code review, and technical documentation.

## License

This code is licensed under the BSD 3-Clause License. A copy of this license is included in the repository.

Please note that only the code under the following paths (`-maxdepth 1`) is under this license:

- `.`
- `foo_mpris/src/`
- `ubjson/`

The remaining code is the foobar2000 SDK and its dependencies, which retain their respective licenses.
