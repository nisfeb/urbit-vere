# Vere, the media appliance build

This is a version of [Vere](https://github.com/urbit/vere), the Urbit runtime, for a ship that holds and plays media. It is made for apps like [Kinora](https://github.com/nisfeb/kinora). The ship itself reads your films, converts them while you watch, and streams them to other ships. There is no helper program beside it.

It is ordinary Vere plus three things:

- **A blob store and a thin event log.** Large data lies beside the event log and not in it.
- **The blob wire**, turned on with `--blob-wire`. It sends large files straight from ship to ship and checks every byte.
- **The media driver**, turned on with `--media-dir`. It links your files where they are, without copying them, and runs ffmpeg to convert what a browser cannot play.

Without those two options it behaves like ordinary Vere with a blob store.

This is experimental software and not an official Urbit release. The blob work is a draft, under review as [urbit/vere#1325](https://github.com/urbit/vere/pull/1325). So far this build has been tested on fake ships, on x86-64 Linux, on one network. **Try it on a comet or a moon first.** Read "Before you move a ship to it" below.

## Install

You need x86-64 Linux, `ffmpeg` 5 or newer, and Zig 0.15.2 to build. There are no ready-made binaries.

### 1. Install ffmpeg

Vere starts two programs, `ffmpeg` and `ffprobe`. One package holds both.

| System | Command |
|---|---|
| Debian 12 or newer, Ubuntu 24.04 or newer | `sudo apt install ffmpeg` |
| Fedora | `sudo dnf install https://mirrors.rpmfusion.org/free/fedora/rpmfusion-free-release-$(rpm -E %fedora).noarch.rpm`, then `sudo dnf install --allowerasing ffmpeg` |
| Arch, Manjaro | `sudo pacman -S ffmpeg` |
| Alpine | `sudo apk add ffmpeg` |

Two common packages do not work:

- **Ubuntu 22.04** has ffmpeg 4.4, which is too old. Films play if the browser can take them as they are, but converting fails.
- **Fedora's own `ffmpeg-free`** has no H.264 encoder, so converting fails there too. Use the RPM Fusion package above.

Check what you have:

```sh
ffmpeg -version | head -1
ffmpeg -hide_banner -encoders | grep libx264
```

The first line must say version 5 or higher. The second command must print a line. If it prints nothing, your ffmpeg cannot convert films.

Vere looks for both programs in its `PATH`. If you start your ship from a service, make sure the service has the same `PATH`.

### 2. Install Zig 0.15.2

It must be this version. On x86-64 Linux:

```sh
curl -LO https://ziglang.org/download/0.15.2/zig-x86_64-linux-0.15.2.tar.xz
tar xf zig-x86_64-linux-0.15.2.tar.xz
export PATH=$PWD/zig-x86_64-linux-0.15.2:$PATH
```

Other systems are on the [Zig download page](https://ziglang.org/download/).

### 3. Build

You also need `git`. This was tested from an empty Ubuntu 24.04 with only `ffmpeg`, `git`, `curl` and `xz-utils` added.

```sh
git clone --single-branch -b media-appliance https://github.com/nisfeb/urbit-vere.git
cd urbit-vere
zig build -Doptimize=ReleaseFast
```

The program is `zig-out/<your platform>/urbit`, for example `zig-out/x86_64-linux-musl/urbit`. Do not add `-Drelease`. It marks the build as part of the official release channel, and the official updates have none of the media parts.

Builds for ARM Linux (`-Dtarget=aarch64-linux-musl`) and for macOS (`-Dtarget=aarch64-macos` or `-Dtarget=x86_64-macos`) compile, but nobody has run them yet. FreeBSD is not tried. [INSTALL.md](INSTALL.md) has the other build options.

### 4. Start your ship

Stop the ship first if it is running. Then start it with the new program:

```sh
./zig-out/x86_64-linux-musl/urbit --blob-wire --media-dir /path/to/films <pier>
```

| Option | What it does |
|---|---|
| `--media-dir DIR` | Lets the ship read media in this folder and the folders below it. Give it once for each folder, up to 16 times. |
| `--blob-wire` | Lets the ship send films to other ships and fetch theirs. Both ships need it. Leave it out if you only watch at home. |

Give these options every time you start the ship. They are not remembered.

### 5. Install an app

The runtime has no pages of its own. An app on the ship does the rest. [Kinora](https://github.com/nisfeb/kinora) is one. It can run with its gateway program or without it, and both work on this Vere.

To run Kinora without the gateway:

1. Follow [Run it without the gateway](https://github.com/nisfeb/kinora#run-it-without-the-gateway) in its README. You build the ship's app and install the desk.
2. Start the ship with `--blob-wire --media-dir <folder>`, as in step 4.
3. Open `/apps/kinora` on your ship and add a library in the owner area.

This way plays films only, for the owner of the ship only, without artwork or subtitles. A friend's film plays only if your browser can play the file as it is. You and your friend must both run without the gateway, or both with it.

## Before you move a ship to it

- **The way back is not certain.** Once this Vere has stored large data outside the event log, an ordinary Vere refuses to start that ship.
- **A backup is not a way back either.** Never start an old copy of a ship that has talked to others since. That breaks its connections to them.
- **Do not run `urbit next` on the ship.** It can fetch an ordinary Vere from the official channel. To update, pull this branch and build again.
- **Do not start the ship with `<pier>/.run`** if it was made with another Vere. That file is a copy of the old program. `urbit dock <pier>`, run with the new program while the ship is stopped, replaces it.

## What it can reach

- Every agent on your ship can ask the media driver to list, link and play files inside the media folders. Name only folders that hold media.
- It reads files in those folders and never writes to them. A link that leads out of them is refused.
- Films go to a browser over `/~_~/media/<token>` on the ship's web port. The token is random, belongs to one film and expires. Whoever has the address can watch that film until then. If you open the ship to the internet, use HTTPS.
- ffmpeg may open local files only, and only real media containers. It runs as the same user as the ship, without a sandbox, so do not add files from people you do not trust.

## Where things go

| | |
|---|---|
| Your films | They stay where they are. The blob store holds a link and a table of checksums for each. |
| A friend's film | In the blob store while you watch it, until the app lets it go. |
| Converted video | In `<pier>/.urb/media` while you watch. It is removed when you stop and when the ship starts. |
| The event log | Only small requests and answers. |

At most three films are converted at once. Each conversion can use several processor cores. There is no hardware encoding yet.

A film is checked each time it is read, against the checksums made when it was linked. If you change or replace a file, it stops playing until the app scans it again.

## When something is wrong

| What you see | What to do |
|---|---|
| `media is off, start with --media-dir` | Start the ship with `--media-dir`. |
| `ffmpeg is not installed`, or `media: cannot run ffmpeg` in the terminal | Install it, or fix the `PATH` of the service that starts the ship. |
| `ffmpeg cannot convert this`, for every film | Your ffmpeg is too old or has no `libx264`. See step 1. |
| `ffmpeg cannot convert this`, for one film | That file is damaged or in a format ffmpeg does not know. |
| `no blob wire` | Start the ship with `--blob-wire`. |
| `media-dir: ...: No such file or directory` | The folder must exist when the ship starts. |

## For app developers

An agent talks to the driver with ordinary Iris requests. It sends a `POST` with a JSON body to `http://media.vere.internal/<op>`. Vere answers it itself and nothing goes over the network. On a Vere without the driver the name does not resolve.

| Op | Body | Answer |
|---|---|---|
| `list` | `path`, empty for the media folders themselves | `path`, `entries` of `name`, `dir`, `size`, and `more` if some were left out |
| `link` | `path` | `root`, `len` |
| `probe` | `root` | What `ffprobe` says about the file, as JSON |
| `open` | `root` or `xfer`, `type`, `ttl` | `token`, `url`, `ttl`. The file as it is, with ranges |
| `open` | `root`, `ms`, `start`, `height`, `audio`, `ttl` | The same, for HLS that is converted while it is watched |
| `close` | `token` | |
| `drop` | `root` | Lets go of a link or of a fetched copy. Never deletes your file |
| `grant` | `root`, `peer`, `rift`, `ttl` | `grant_id`, `ticket`, `root`, `len`, `expires_ms`, to send to the other ship |
| `revoke` | `grant_id` | |
| `pull` | `peer`, `root`, `grant_id`, `ticket`, `len` | `id`. Then `open` it with `xfer` to watch while it arrives |
| `xfer`, `cancel` | `id` | The state of a transfer, or its end |

Times are in milliseconds (`ms`, `start`) and seconds (`ttl`, at most a day). An error is a status of 400 or more with `{"error": "..."}`.

- **Use a new wire for each request.** Iris drops a second request on a wire that still waits for the first.
- **Keep a root as text.** Never put a `[%blob ...]` cell in an event, because the event log would then hold on to the film.
- **The driver does not know who may watch.** That is the agent's decision, before it asks for a link or a grant.

The code is in [`pkg/vere/io/media.c`](pkg/vere/io/media.c) and [`media.h`](pkg/vere/io/media.h).

## Keeping this branch

`media-appliance` is a long-lived branch. It holds everything the appliance needs, and it is not meant to be merged into Vere as it is. Parts of it are offered to Vere one by one, from their own branches.

- It is built on `develop` of urbit/vere. New work from there and from the blob branches comes in by merge. The branch is never rebased or force-pushed, so a `git pull` always works.
- On a conflict in `README.md`, keep this one.
- After a merge, run `zig build blob-test bwire-test -Doptimize=ReleaseFast`, and then Kinora's `scripts/e2e/m10-nogateway.mjs`.
- Do not name a branch of this repository `develop`, `release`, `master` or `next/kelvin/*` for this work. The upstream workflows build and publish from those names.

## Licence

MIT, like Vere. See [LICENSE.txt](LICENSE.txt). ffmpeg is a separate program with its own licence, and it is not part of this repository.
