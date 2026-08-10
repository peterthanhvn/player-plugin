# Player core

`core/runtime` is the single production implementation of the player. There is
no legacy/alternate core in this repository.

## Layout

```text
core/runtime/
├── include/
│   └── player.h              Public C ABI; no Qt dependency
└── src/
    ├── player.c              Lifecycle, public API and configuration
    ├── player_stream.c       Open/close, demux and stream selection
    ├── player_threads.c      Decode, filter, PTS scheduling and delivery
    ├── decoder.c             FFmpeg send/receive decode loop
    ├── packet_queue.c        Compressed-packet ownership and backpressure
    ├── frame_queue.c         PTS-ordered decoded-frame queues
    ├── frame_slot.c/.h       Latest scheduled frame for VideoItem
    ├── hw_decoder.c/.h       D3D11VA setup, fallback and frame transfer
    ├── player_record.c       Packet remux recording
    ├── player_source_client.c Custom client packet source adapter
    ├── client.c/.h           Client transport
    ├── player_compat.c/.h    Platform threads and synchronization
    └── third_party/          Vendored implementation details
```

## Video path

```text
source → packet_queue → decoder → video filter → frame_queue
       → process_thread (PTS) → frame_slot → VideoItem → QRhi
```

`process_thread` is the only FrameSlot publisher. Decode threads never publish
frames directly.

## Hardware decode ownership

All D3D11VA code belongs to `hw_decoder.c`; other modules call the small
interface declared by `hw_decoder.h`.

```text
d3d11va-qt → d3d11va-shared → software
```

- `d3d11va-qt` retains the native texture for QRhi rendering.
- `d3d11va-shared` downloads into a CPU frame because its texture is owned by a
  different D3D11 device.
- software/unusual formats are normalized to I420 or NV12 in `video_thread`.
