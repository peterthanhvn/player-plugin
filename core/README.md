# Core architecture

The core exposes a small C ABI through `player.h`. FFmpeg and platform-specific
types must remain private to the implementation modules.

## Modules

- `player.c`: player lifecycle, RTSP demux, read/decode threads and public API.
- `hw_decoder.c`: D3D11VA device creation, backend fallback, decoder opening and
  hardware-frame normalization. This is the only core module that includes
  D3D11 headers.
- `packet_queue.c`: bounded packet handoff from the read thread to the decode
  thread.
- `frame_slot.c`: reference-counted latest-frame publication to renderers.
- `pix_fmt_map.c`: maps FFmpeg pixel formats to the public renderer formats.
- `thread_compat.h`: the minimal Win32 synchronization/thread abstraction used
  by the C core.

## Dependency direction

```text
player.h                    public, no FFmpeg/platform types
   ↑
player.c                    orchestration and C API
   ├── hw_decoder.c         D3D11VA + software fallback
   ├── packet_queue.c       packet ownership
   ├── frame_slot.c         frame ownership
   └── pix_fmt_map.c        format normalization
```

`hw_decoder.h` is internal. UI/plugin code must query backend state only through
the functions exported by `player.h`.

## Hardware fallback

```text
Qt D3D11 device → shared FFmpeg D3D11 device → software decoder
```

Only `d3d11va-qt` produces native frames that the renderer can consume without
a CPU download. `d3d11va-shared` still decodes on hardware, then normalizes the
frame through `av_hwframe_transfer_data()` because it belongs to another D3D11
device.
