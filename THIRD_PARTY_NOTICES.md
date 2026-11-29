# Third-party notices

This project contains code derived from, or bundled from, the projects below.
Their copyright and permission notices are reproduced here as their licenses
require. Files that contain derived code also keep a header naming the origin.

The game itself (libyoyo.so, libc++_shared.so, game.droid and all other APK
contents) is **not** included and is not covered by any license in this
repository.

---

## stt16bit_nx (Nintendo Switch wrapper for Sonic Triple Trouble 16-Bit)

Used for: the overall loader design and code adapted in `src/so_util.c`,
`src/imports.c`, `src/libc_shim.c`, `src/pthread_shim.c`, `src/jni_fake.c`,
`src/asset.c` and `src/opensles.c`.

The Switch wrapper is itself based on max_nx by fgsfds (fgsfdsfgs), ct_nx by
NaGaa95, and the Android `.so` loading technique pioneered by TheOfficialFloW
(Andy Nguyen) in his PS Vita ports. Their per-file headers
("Copyright (C) 2021 Andy Nguyen, fgsfds ... MIT license") are kept in the
derived files.

```
MIT License

Copyright (c) 2026 BESK Entertainment

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

Per-file notice carried by `so_util`, `imports`, `util` in the original
(max_nx / Vita lineage):

```
Copyright (C) 2021 Andy Nguyen, fgsfds
This software may be modified and distributed under the terms
of the MIT license.
```

Credits: fgsfds ([max_nx](https://github.com/fgsfdsfgs/max_nx)),
NaGaa95 ([ct_nx](https://github.com/NaGaa95/ct_nx)),
TheOfficialFloW (Vita `.so` loader technique), BESK Entertainment (stt16bit_nx).

---

## miniz

Used for: reading the APK (zip) in `src/apk_extract.c`.
Bundled unmodified in `third_party/miniz/`. License (MIT) in
`third_party/miniz/LICENSE`:

```
Copyright 2013-2014 RAD Game Tools and Valve Software
Copyright 2010-2014 Rich Geldreich and Tenacious Software LLC

All Rights Reserved.

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in
all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
THE SOFTWARE.
```

---

## Not copied: RetroArch `pkg/apple/JITSupport.m` (GPL)

The iOS 26 / TXM JIT flow in `src/jit.c` follows the *public protocol*
documented by StikDebug (StikJIT `INTEGRATION.md`: `brk #0xf00d` with
`x16 = 1` to prepare a region and `x16 = 0` to detach). RetroArch's
implementation was read only to understand the approach; no code from it is
included.
