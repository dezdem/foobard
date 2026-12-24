
# Building foo_mpris

This document describes how to build the Windows `foo_mpris.dll` component on Linux using Docker, MSVC headers/libraries and Clang.

The tested environment is Debian Trixie running in Docker, with the MSVC toolchain installed through `msvc-wine` and Clang 20.

The build procedure below describes the x64 build.

## Requirements

On the Linux host:

- Docker
- Git
- A local checkout of this repository

Inside the Debian container:

- MSVC toolchain and Windows SDK
- `msvc-wine`
- Clang 20
- GNU Make

## 1. Create the Docker container

From the repository root on the host:

```bash
docker run -it \
    --name foobard-build \
    --network host \
    -v "$(pwd):/root/result" \
    debian:trixie-slim bash
```

The repository is mounted inside the container at `/root/result`.

The container is persistent. To enter it again later:

```bash
docker start -ai foobard-build
```

The examples below assume the container is running as root.

## 2. Install build dependencies

Inside the container:

```bash
export DEBIAN_FRONTEND=noninteractive

apt update
apt -y dist-upgrade

apt --no-install-recommends -y install \
    make mingw-w64 llvm clang lld gawk \
    git python3 msitools ca-certificates \
    lsb-release wget gnupg
```

## 3. Install MSVC using msvc-wine

Clone the `msvc-wine` helper scripts:

```bash
git clone --depth=1 \
    https://github.com/mstorsjo/msvc-wine.git \
    "$HOME/msvc-wine"
```

Download and install the MSVC toolchain:

```bash
echo "yes" | "$HOME/msvc-wine/vsdownload.py" \
    --dest "$HOME/foobard_msvc"

"$HOME/msvc-wine/install.sh" "$HOME/foobard_msvc"
```

The following commands select the x64 toolchain and initialize its environment:

```bash
LEGACY_BUILD=false

BIN="$HOME/foobard_msvc/bin/$(
    $LEGACY_BUILD && echo -n x86 || echo -n x64
)" . "$HOME/msvc-wine/msvcenv-native.sh"
```

Run the environment initialization again whenever starting a new shell inside the container.

## 4. Install Clang 20

Install Clang 20 from the official LLVM APT repository:

```bash
wget -qO /tmp/llvm.sh https://apt.llvm.org/llvm.sh
bash /tmp/llvm.sh 20
```

Create a small directory that exposes Clang 20 as `clang++`:

```bash
mkdir -p /tmp/clang20-bin
ln -sf "$(command -v clang++-20)" /tmp/clang20-bin/clang++
```

This allows the Makefile to invoke Clang 20 without modifying the project's compiler configuration.

## 5. Apply Windows SDK header compatibility symlinks

Some Windows SDK and MSVC headers have capitalization differences that cause include failures in this Linux-based build environment.

Create the following compatibility symlinks:

```bash
COMPILER_VERSION="$(
    ls -1 "$HOME/foobard_msvc/VC/Tools/MSVC/" | head -n1
)"

WINDOWS_VERSION="$(
    ls -1 "$HOME/foobard_msvc/Windows Kits/" | head -n1
)"

WINDOWS_KIT_VERSION="$(
    ls -1 "$HOME/foobard_msvc/Windows Kits/$WINDOWS_VERSION/Include/" |
    head -n1
)"

MSVC_INCLUDE="$HOME/foobard_msvc/VC/Tools/MSVC/$COMPILER_VERSION/atlmfc/include"

SDK_INCLUDE="$HOME/foobard_msvc/Windows Kits/$WINDOWS_VERSION/Include/$WINDOWS_KIT_VERSION"

ln -sfn "$MSVC_INCLUDE/ATLComMem.h" \
    "$MSVC_INCLUDE/atlcommem.h"

ln -sfn "$SDK_INCLUDE/shared/mmreg.h" \
    "$SDK_INCLUDE/shared/MMReg.h"

ln -sfn "$SDK_INCLUDE/shared/sdkddkver.h" \
    "$SDK_INCLUDE/shared/SDKDDKVer.h"

ln -sfn "$SDK_INCLUDE/um/gdiplus.h" \
    "$SDK_INCLUDE/um/GdiPlus.h"

ln -sfn "$SDK_INCLUDE/um/objbase.h" \
    "$SDK_INCLUDE/um/Objbase.h"
```

## 6. Prepare the source checkout

The container's `/root/result` directory is the host repository mount.

For the build, create a separate source directory. This avoids placing Windows build artifacts and temporary compatibility symlinks directly in the host checkout.

```bash
mkdir -p /root/foobard-new

tar \
    --exclude=.git \
    --exclude=build \
    --exclude='*.dll' \
    --exclude='*.zip' \
    -C /root/result -cf - . |
tar -C /root/foobard-new -xf -
```

Create project-specific header compatibility symlinks:

```bash
ln -sfn \
    /root/foobard-new/foo_mpris/foobar2000/helpers/StdAfx.h \
    /root/foobard-new/foo_mpris/foobar2000/helpers/stdafx.h

ln -sfn \
    /root/foobard-new/foo_mpris/libPPUI/wtl-pp.h \
    /root/foobard-new/foo_mpris/libPPUI/WTL-PP.h
```

When rebuilding after source changes, refresh `/root/foobard-new` from `/root/result` using the same copy procedure. Do not build from an old checkout that may contain outdated source files.

## 7. Build the x64 DLL

Initialize the MSVC environment if this is a new shell:

```bash
LEGACY_BUILD=false

BIN="$HOME/foobard_msvc/bin/$(
    $LEGACY_BUILD && echo -n x86 || echo -n x64
)" . "$HOME/msvc-wine/msvcenv-native.sh"
```

Build:

```bash
cd /root/foobard-new/foo_mpris

make clean
PATH="/tmp/clang20-bin:$PATH" make -j"$(nproc)"
```

The resulting DLL is:

```text
/root/foobard-new/foo_mpris/build/foo_mpris.dll
```

## 8. Verify the output

Check that the DLL exists:

```bash
ls -lh build/foo_mpris.dll
```

Inspect its PE headers and architecture:

```bash
llvm-readobj --file-headers build/foo_mpris.dll
```

For an x64 build, the output should identify:

```text
Format: COFF-x86-64
Arch: x86_64
Machine: IMAGE_FILE_MACHINE_AMD64
```

Inspect strings associated with the custom implementation:

```bash
strings build/foo_mpris.dll |
    grep -Ei 'cacheArtwork|foo_mpris_events|album|volume|MPRIS'
```

Record its checksum:

```bash
sha256sum build/foo_mpris.dll
```

## 9. Copy the DLL to the host repository

The host repository is mounted at `/root/result`:

```bash
cp -v build/foo_mpris.dll /root/result/foo_mpris.dll
```

Verify the source and copied DLL have matching checksums:

```bash
sha256sum \
    build/foo_mpris.dll \
    /root/result/foo_mpris.dll
```

The DLL is ignored by Git through the repository's `*.dll` ignore rule. It is a build artifact, not a source file.

If the host user cannot modify the copied file because it is owned by root, correct ownership on the host:

```bash
sudo chown "$USER":"$(id -gn)" ~/builds/foobard/foo_mpris.dll
```

## Notes

- The procedure above has been tested for x64.
- The build may emit warnings from bundled WTL headers, including `-Wnontrivial-memcall` in `wtl/atlgdi.h`. These warnings did not prevent the tested build from completing.
- A successful link does not replace runtime testing. Install the DLL in foobar2000 and verify MPRIS functionality after making changes.
- The MSVC and Windows SDK versions are discovered dynamically by the setup commands rather than hardcoded.
- The build directory and DLL are generated artifacts and should not be committed as source.
