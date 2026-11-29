# STT16 iOS (experimental)

An experimental loader that runs the official **Android** build of
*Sonic Triple Trouble 16-Bit* (v1.2.8, GameMaker) on an iPhone. It loads the
game's own ARM64 `libyoyo.so` and `libc++_shared.so` into memory and gives
them a small fake Android around them (libc, pthreads, JNI, OpenGL ES/EGL,
OpenSL ES, AAssetManager) built on iOS frameworks.

> **Status: Milestone 1, untested on a real device.** The code builds and the
> loader core passes host unit tests, but nobody has run it on an iPhone yet.
> Expect a few rounds of "send me your log.txt" before the game boots.

**No game files are included.** You download the free game yourself from
https://gamejolt.com/games/sonictripletrouble16bit/322794 and pick the APK
inside the app.

👉 **Players: read [docs/iOS-GUIDE.md](docs/iOS-GUIDE.md)** (SideStore install,
StikDebug JIT incl. iOS 26 `universal.js`, getting the APK, where `log.txt` is).

## How it works

| Part | File(s) |
|---|---|
| ELF loader: 16 KB pages, RELA/RELR/APS2 relocations, weak + poisoned imports, static TLS | `src/so_util.c` |
| `mrs Xt, TPIDR_EL0` → `adrp Xt, <fake TLS page>` (stack-protector canary at +0x28) | `src/so_util.c` |
| JIT: classic `CS_DEBUGGED` + `mprotect`, iOS 26 TXM via StikDebug `brk #0xf00d` protocol, SIGTRAP fallback, self-test | `src/jit.c`, `src/abi_tramp.S` |
| Android (AAPCS64) ↔ Apple arm64 variadic bridging; printf/scanf converters; binary128 `long double` | `src/abi_tramp.S`, `src/aa_format.c` |
| bionic libc / pthread / errno / flag translation | `src/libc_shim.c`, `src/pthread_shim.c`, `src/bionic_compat.c` |
| Import table | `src/imports.c` |
| Fake JNI (one argument reader for `...`, `va_list`, `jvalue[]`) | `src/jni_fake.c` |
| EGL → EAGL (OpenGL ES 3) with framebuffer-0 remap, GLboolean and >8-arg wrappers | `src/gles_shim.m` |
| OpenSL ES → RemoteIO AudioUnit | `src/opensles.c` |
| Game thread (16 MB stack, CADisplayLink pacing), touch + GCController | `src/game.c`, `src/main.m` |
| APK extraction (miniz) | `src/apk_extract.c` |
| `Documents/log.txt` + `log-previous.txt`, step markers, crash handler (PC relative to libyoyo base, names of unresolved imports) | `src/log.c` |

## Building

On a Mac with Xcode:

```sh
make            # -> build/STT16.ipa (Payload/STT16.app zipped)
make check      # syntax-check every source against the iOS SDK
```

If [`ldid`](https://github.com/ProcursusTeam/ldid) is installed the binary is
signed with `get-task-allow` (`Resources/entitlements.plist`); otherwise
`codesign -s -` is used on macOS. SideStore re-signs on install anyway.

Without a Mac (Linux, clang + lld + an iPhoneOS SDK such as
[theos/sdks](https://github.com/theos/sdks)):

```sh
make SDK=/path/to/iPhoneOS16.5.sdk CC=clang   # needs ld64.lld on PATH
```

Host unit tests (Linux on arm64 — its calling convention is Android's):

```sh
make test
```

GitHub Actions builds `STT16.ipa` on every push (artifact) and publishes a
pre-release for tags named `ios-v*`.

## Credits

- **BESK Entertainment** — [stt16bit_nx](https://gamejolt.com/games/sonictripletrouble16bit/322794),
  the Nintendo Switch wrapper this port is based on (MIT).
- **fgsfds** ([fgsfdsfgs](https://github.com/fgsfdsfgs)) for
  [max_nx](https://github.com/fgsfdsfgs/max_nx) and **NaGaa95** for
  [ct_nx](https://github.com/NaGaa95/ct_nx), which the Switch wrapper builds on.
- **TheOfficialFloW** (Andy Nguyen) for the Vita ports that pioneered loading
  Android `.so` files on other systems.
- **StikDebug** for the documented iOS 26 JIT protocol, and **SideStore**.
- **Rich Geldreich** et al. for [miniz](https://github.com/richgel999/miniz) (MIT).
- **Noah Copeland** and team for *Sonic Triple Trouble 16-Bit*.

See [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) for licenses.

## Legal

This project has no affiliation with SEGA, YoYo Games or the creators of
*Sonic Triple Trouble 16-Bit*. "Sonic the Hedgehog" is a trademark of SEGA.
"GameMaker" is a trademark of YoYo Games Ltd.

No game files or game code are included in this repository or in the IPA, and
none are downloaded by the app: you supply the official APK yourself. The
game's files stay the property of their copyright holders. Please get the
game from its official page.

The source code in this repository is MIT-licensed (see [LICENSE](LICENSE)),
except third-party parts under their own (MIT) licenses as listed in
THIRD_PARTY_NOTICES.md.
