# C API

Header: [`include/thd/thd.h`](../include/thd/thd.h) (C17 and C++20).
Libraries: `libthd.a` (static) and `libthd.dll` + `libthd.dll.a` (shared;
define `THD_SHARED` when compiling against the DLL). Built with MinGW-w64
GCC; the DLL depends only on Windows system libraries.

The 0.5.1 DLL exports 14 `thd_*` functions including `thd_report_init_sized`
and the legacy `thd_report_init`. Feed elementary FBA bytes to this API.
Sequential Matroska demuxing lives in the CLI. For static linking use the
G++ linker with `-l:libthd.a -lthd_core -lthd_crc` in that order.

Example: [`examples/c/thd_decode_example.c`](../examples/c/thd_decode_example.c),
built as C17 by the default build and run by `ctest` (`c_example`).

## Model

```c
thd_decoder_options opt;
thd_decoder_options_init(&opt);           /* sets struct_size and defaults */
opt.presentation = THD_PRESENTATION_BEST8;
thd_decoder* d;
if (thd_decoder_create(&opt, &d) != THD_OK) { /* handle */ }

thd_frame f;
thd_frame_init(&f);
for (;;) {
    thd_status s = thd_decoder_next(d, &f);
    if (s == THD_OK) { /* use f.pcm[0 .. f.samples*f.channels) */ continue; }
    if (s == THD_END_OF_STREAM) break;
    if (s != THD_NEED_MORE_DATA) { /* error, e.g. presentation unavailable */ break; }
    /* read more input */
    n = fread(buf, 1, sizeof buf, in);
    if (n) thd_decoder_push(d, buf, n); else thd_decoder_finish(d);
}
thd_report r;
thd_report_init(&r);
thd_decoder_get_report(d, &r);
thd_decoder_destroy(d);
```

## Functions

| Function | Notes |
|---|---|
| `thd_version()`, `thd_version_string()` | `(major << 16) \| (minor << 8) \| patch`; static string |
| `thd_status_string(status)` | static string |
| `thd_decoder_options_init`, `thd_frame_init`, `thd_report_init` | zero the struct and set `struct_size` (and option defaults) |
| `thd_decoder_create(options, &decoder)` | `options` may be NULL. Errors: invalid argument, struct size, out of memory |
| `thd_decoder_destroy(decoder)` | NULL allowed |
| `thd_decoder_push(decoder, data, size)` | copies the bytes; any chunk size |
| `thd_decoder_finish(decoder)` | end of input |
| `thd_decoder_next(decoder, &frame)` | `THD_OK`, `THD_NEED_MORE_DATA`, `THD_END_OF_STREAM`, `THD_ERROR_PRESENTATION_UNAVAILABLE` |
| `thd_decoder_channel_label(decoder, ch)` | label of channel `ch` of the latest frame (`"L"`, `"LFE"`, `"Obj3"`, …) or NULL |
| `thd_decoder_get_report(decoder, &report)` | counters and outcome so far |

### Report size

The function-like macro `thd_report_init(&r)` calls
`thd_report_init_sized(&r, sizeof(thd_report))`. You can also call
`thd_report_init_sized(&r, sizeof r)` directly. Both require the updated DLL.
The original symbol, including `&thd_report_init` and `(thd_report_init)(&r)`,
initializes only the 0.5.0 prefix (168 bytes on MinGW x64). Use the sized
function for callbacks that need the tail counters.

Pass the actual writable byte count. NULL and zero are no-ops. The sized
initializer clears exactly that many bytes and records the size if it fits
in uint32_t and the buffer holds the field. The getter requires a readable
size field, rejects sizes below 168 on MinGW x64, and leaves bytes beyond
the smaller of the caller and library sizes untouched.

## Ownership and lifetime

- `frame.pcm` and label strings belong to the decoder and remain valid until
  the next `thd_decoder_next()` or `thd_decoder_destroy()` on that handle.
- A handle must not be used by two threads at once; separate handles are
  independent.
- No C++ exception crosses the API: allocation failure is reported as
  `THD_ERROR_OUT_OF_MEMORY`, anything unexpected as `THD_ERROR_INTERNAL`.

## Frames

| Field | Meaning |
|---|---|
| `channels`, `samples`, `sample_rate` | layout of this frame |
| `bits_per_sample` | always 24: `pcm` values are signed 24-bit-scale integers in `int32_t` |
| `presentation_kind` | `THD_KIND_2CH/6CH/8CH/16CH` |
| `flags` | `THD_FRAME_CONCEALED` (silence for undecodable audio), `THD_FRAME_GAP_FILL` (silence for audio lost to damage), `THD_FRAME_DISCONTINUITY` (timeline jump before this frame), `THD_FRAME_OUTPUT_TIME_KNOWN`, `THD_FRAME_COPY` |
| `output_time` | stream clock in sample periods (unwrapped `output_timing`) |
| `discontinuity_samples` | size of the jump when `DISCONTINUITY` is set |
| `access_unit_index` | index of the access unit |

Channel order is Dolby's order for the presentation, not WAVE mask order;
use `thd_decoder_channel_label` to identify channels.

## Report

`thd_report` distinguishes framing problems (`leading_bytes_skipped`,
`damaged_bytes_skipped`, `resyncs`, `truncated_tail_bytes`), corrupt data
(`check_word_failures`, `segments_failed`, `restart_crc_failures`),
concealment (`concealed_units`, `gap_fills`, `gap_samples`), timeline jumps
(`discontinuities`), and reconstruction verification (`lossless_compared`,
`lossless_failed`, `lossless_unverifiable`,
`substreams_lossless_unverified`). `outcome` summarises:
`CLEAN`, `WARNINGS`, `CONCEALED`, `LOSSLESS_FAILURE`.

`measured_peak_bits` and `measured_unused_lsbs` describe the selected
presentation's decoded signal (TrueHD does not signal the source bit depth).

A clean outcome does **not** imply that lossless checks were compared:
check `substreams_lossless_unverified`. `tail_unverified_units` /
`tail_unverified_samples` (added in 0.5.1) give the final interval after the
last restart header, which no lossless_check can cover. Callers built against
0.5.0 pass the smaller struct size and are still served; nothing beyond their
`struct_size` is written.

## Versioning

Every struct begins with `struct_size`. Fields are only appended in later
versions; the library fills the fields it knows and rejects sizes below the
first version with `THD_ERROR_STRUCT_SIZE`.
