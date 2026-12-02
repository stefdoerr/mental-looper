# Mental Looper — build & release reference

Everything for building, cross-compiling, testing, and publishing Mental Looper. New here?
Start with the [README](README.md#install).

## Build targets

| Command                       | What it does |
|-------------------------------|--------------|
| `make`                        | Build `bin/mental-looper.{lv2,vst3,clap}` (host toolchain) |
| `make beta`                   | Build `bin/mental-looper-beta.lv2` (side-by-side variant) |
| `./install.sh`                | Copy to MOD Desktop's user-plugin dir |
| `BETA=1 ./install.sh`         | Install the beta variant |
| `make install`                | Copy to `/usr/lib/lv2/` (use `sudo`) |
| `make dwarf-image`            | One-time: build aarch64 cross-toolchain image (~30-60 min) |
| `make dwarf-build`            | Cross-compile → `build/dwarf/mental-looper.lv2` (~10 s) |
| `make dwarf-deploy`           | scp the bundle to a connected Dwarf + restart services |
| `make dwarf`                  | Cross-build + deploy in one step |
| `make test`                   | Build + run the DSP regression tests in `tests/` under ASAN |
| `make manual`                 | Render `docs/manual/*.html` → PDF via headless Chrome (commit both) |
| `make patchstorage-build`     | Cross-build the three Patchstorage bundles into `build/patchstorage/<slug>/` |
| `make patchstorage-prepare`   | Assemble + inspect the upload payload under `build/ps-upload/dist/` |
| `make patchstorage PS_USER=<username>` | Build, prepare, and push to patchstorage.com (password prompted) |
| `make release version=0.0.1`  | Bump `VERSION`, build, package, tag, push, and `gh release create` with the Patchstorage LV2 bundles + manual attached (CI adds the MOD Duo/Duo X/Dwarf bundles, their install link and the desktop VST3/CLAP) |
| `make clean`                  | Delete `bin/`, `build/` |

The `dwarf-*` targets need Docker. `make patchstorage*` targets also need
Docker (see "Publishing to Patchstorage" below). `make release` needs the
`gh` CLI authenticated to the GitHub repo.

Plain `make` builds all three desktop formats (LV2 + VST3 + CLAP) with your host
toolchain — copy the `.vst3` / `.clap` into `~/.vst3` / `~/.clap` to test in a DAW.
The portable, cross-platform desktop binaries (Linux, Windows, macOS) are built by
GitHub Actions on each `v*` tag, not by `make` — see below.

## The DPF patch

DPF can't hand LV2 host features to a plugin or answer extra `extension_data()` URIs,
which the MOD HMI (footswitch labels/LEDs) and aLabs widgets need. So the `dpf`
submodule stays pinned and clean in git (`ignore = dirty` in `.gitmodules`), and every
build target that compiles DPF code first runs `make dpf-patch`, which applies
`patches/dpf-lv2-hooks.patch` to its working tree (a no-op once applied). The patch adds
`d_nextLv2Features` (the host's features, non-null only inside the `Plugin` constructor
of an LV2 build) and, with `DISTRHO_PLUGIN_WANT_LV2_EXTENSION_DATA`, forwards unknown
`extension_data()` URIs to the plugin's `d_lv2PluginExtensionData()`. With
`DISTRHO_PLUGIN_WANT_LV2_PATCH_OUTPUT` it adds an `lv2_events_out` port (right after
`lv2_events_in`, declared with `patch:Message`) and calls the plugin's
`d_lv2PluginWriteEvents()` once per `run()` to write events there: the face's waveform
frame. An old patched tree (without that hook) is reset and re-patched. The vendored
headers live in `plugins/MentalLooper/hmi/`, the matching TTL lines in
`plugins/MentalLooper/hmi.ttl.in`, and `make test-lv2` checks it all with a fake LV2 host.
To change the patch, edit the files under `dpf/` and run
`git -C dpf diff > patches/dpf-lv2-hooks.patch`.

## Publishing to Patchstorage

Mental Looper also wires up publishing to [patchstorage.com](https://patchstorage.com)'s
LV2-plugins platform (`linux-amd64`, `rpi-aarch64`, and `patchbox-os-arm32` targets):

- `make patchstorage-build` — cross-build all three bundles
- `make patchstorage-prepare` — assemble + inspect the upload payload before publishing
- `make patchstorage PS_USER=<username>` — build, prepare, and push (password prompted
  interactively)

Fill in `patchstorage.json` at the repo root (`source_code_url` / `donate_url`)
before publishing. See
[`patchstorage-build/README.md`](patchstorage-build/README.md) for prerequisites and details.

## MOD Cloud Builder

[`mod-build/mental-looper.mk`](mod-build/mental-looper.mk) is a mod-plugin-builder recipe that
builds the tagged release from GitHub (`make release` bumps its tag). On each pushed tag,
[`.github/workflows/mod-release.yml`](.github/workflows/mod-release.yml) uses it twice:

- **units:** builds the MOD Duo, Duo X and Dwarf bundles with the prebuilt
  `cbix/mod-plugin-builder:<platform>` images and attaches them to the release.
- **cloud:** [`mod-build/cloud_build.py`](mod-build/cloud_build.py) sends it to the
  [MOD Cloud Builder](https://builder.mod.audio) as a persistent build (what its upload page does)
  and puts the returned install link, which installs the plugin from the browser onto a unit
  connected over USB, in the release notes. The README points at the latest release's link.

Both wait for the release `make release` creates. To redo an existing release, run the workflow by
hand (Actions > mod-release > Run workflow) with its tag; with a commit or branch instead, it only
builds, and the bundles are the run's artifacts.

The Duo and Duo X images (cbix publishes `modduo`, `modduox`, `moddwarf`, not the `-new` toolchains
the Cloud Builder uses) compile with GCC 4.9: no brace-initialising a struct whose members have
defaults (give it a constructor). `make test` checks the plugin compiles as C++11, which catches it.

## Project layout

```
.
├── plugins/MentalLooper/             - the DPF plugin
│   ├── MentalLooperPlugin.{hpp,cpp}  - plugin class, parameters (frozen port list), HMI glue
│   ├── dsp/                       - header-only looper engine (loop, deltas, block pool)
│   ├── hmi/, hmi.ttl.in           - vendored MOD HMI / aLabs widget headers + TTL lines
│   ├── DistrhoPluginInfo.h        - LV2 identity (stable + beta)
│   ├── modgui/                    - MOD pedalboard GUI (HTML/CSS/JS, knob sprite, screenshot)
│   ├── modgui.ttl                 - MOD GUI declaration
│   └── Makefile                   - DPF inner build glue (BETA=1 retags here)
├── docs/manual/                   - PDF manual (HTML source + generated PDF)
├── tests/                         - host-less DSP tests (`make test`), LV2 host tests (`make test-lv2`)
├── patches/                       - the DPF patch (see above)
├── dpf/                           - DISTRHO Plugin Framework (git submodule)
├── mod-build/                     - self-contained Dwarf cross-build setup
├── patchstorage-build/            - Patchstorage cross-build + publish pipeline
├── patchstorage.json              - per-plugin metadata (source_code_url, donate_url)
├── Makefile                       - top-level build + install + Dwarf + release
├── install.sh                     - MOD Desktop installer
├── README.md                      - entry point
└── INSTRUCTIONS.md                - instructions for an LLM continuing this work
```

## Local builds vs. CI

Desktop **VST3 + CLAP** (Linux, Windows, macOS) are built by **GitHub Actions**
(`.github/workflows/desktop-release.yml`, via DISTRHO's `dpf-makefile-action`) on
each `v*` tag and attached to the release — macOS can't be built on a Linux machine,
and these use the runners' native toolchains, so CI is their natural home.

**MOD unit bundles are built by CI too** (`.github/workflows/mod-release.yml`, see "MOD Cloud
Builder" above), from prebuilt mod-plugin-builder images, so no toolchain is assembled on the
runner. `make dwarf` stays the way to try a change on a connected Dwarf.

**Patchstorage bundles stay local.** `make release` builds them **on your machine** and uploads
them via `gh release create`: their platform images are already there and a build is ~10 s. So
one `make release` creates the release with those bundles, and CI appends the rest to it.
