# Day 07b-1 — Report ABI and C17 DLL client

## Baseline

HEAD was 36ed92c. The five commits inspected were 36ed92c, 066c6a5,
e34a0ad, e5ad424 and 75b2087. Existing modifications covered docs/CLI.md,
tests/CMakeLists.txt, tests/test_ffmpeg_diff.cpp and tools/cli/main.cpp.
Untracked files were docs/reports/day06_audit.md, docs/reports/day07a.md,
tests/cli_test.hpp, tests/test_capi_dll.c and tests/test_cli_pipes.cpp.
The DLL test already had a legacy probe and CMake registration. The getter
bounded its writes, but the initializer cleared the entire current layout.

## Layout and changes

GCC targeting x86_64-w64-mingw32 accepted C17 static assertions against
the header from 066c6a5. The DLL client confirmed the same measurements.
The last legacy field, presentation_missing, starts at 160 and ends at
164 exclusive. Four padding bytes bring the 8-byte-aligned size to 168.
The two uint64_t tail counters occupy offsets 168 and 176, giving 184 bytes.

- include/thd/thd.h:156-159 adds the sized declaration and redirects ordinary calls.
- src/capi/thd_capi.cpp:35-40 checks the rounded legacy end and first tail offset.
  Lines 85-95 keep the exported initializer at 168 bytes and implement sized clearing.
- docs/C_API.md:52-65 documents size bounds and legacy function pointers.
- tests/test_capi_dll.c:10-51 checks the frozen layout and all 16 guard bytes
  after initialization and retrieval. Lines 53-85 cover NULL, sizes 0–4
  and a 200-byte future buffer. Lines 87-128 exercise the current report
  on _refs/vectors/atmos.thd. The clean four-substream decode yielded
  128 frames, 5,120 sample periods and 40,960 interleaved values at 48 kHz.
  The tail counters reported 128 units and 5,120 samples.
- tests/CMakeLists.txt:38-46 already linked thd_shared in strict C17 and
  prepended its target directory to PATH through ENVIRONMENT_MODIFICATION.
  Reused unchanged. The getter at src/capi/thd_capi.cpp:196 also needed no edit.

## Verification

Both existing trees rebuilt with cmake --build. CTest ran with -j 4 --output-on-failure.

| Tree | Passed | Warnings | Skips | Traps |
| --- | ---: | ---: | ---: | ---: |
| build | 18/18 | 0 | 0 | 0 |
| build/mingw-debug-ubsan | 18/18 | 0 | 0 | 0 |

The debug DLL and client used -fsanitize=undefined -fsanitize-trap=undefined.
The standalone header check exited 0 without diagnostics.

```powershell
gcc -std=c17 -pedantic-errors -Wall -Wextra -Werror -Iinclude -fsyntax-only tests/capi_header_c17.c
```

Both libthd.dll files showed pei-x86-64 under objdump -p and the same 14
named exports. The original 13 remain, with thd_report_init_sized added.

```text
thd_decoder_channel_label  thd_decoder_create        thd_decoder_destroy
thd_decoder_finish         thd_decoder_get_report    thd_decoder_next
thd_decoder_options_init   thd_decoder_push          thd_frame_init
thd_report_init            thd_report_init_sized     thd_status_string
thd_version                thd_version_string
```

Imports were KERNEL32.dll and api-ms-win-crt-*-l1-1-0.dll only.
Both used convert, environment, heap, locale, private, runtime, stdio,
string and utility. Debug also used filesystem. Both test executables
imported both initializer names from libthd.dll.
