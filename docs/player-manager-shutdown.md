# PlayerManager shutdown

PlayerManager in plugin/runtime/playermanager.{h,cpp} owns the I/O pool, counts native
Players/jobs, and owns pending open-result callbacks. PlayerHandle subscribes
to shutdown and delegates create/destroy/job submission to the manager.
The manager is process-wide, not per QML engine. Its tiny QObject survives to
process exit; explicit shutdown joins native work and leaves the pool empty.

## Host integration

PlayerHandle automatically installs ApplicationShutdown on the GUI thread when
first constructed. Python hosts only prepare/configure the SDK and use normal
Qt quit semantics. The hook intercepts QEvent::Quit, drains managed work, then
reissues quit. It does not change quitOnLastWindowClosed or connect lastWindowClosed.
Tray hosts retain their existing policy; closing their last window does not
stop the runtime. iVMS queues QApplication.quit when its main window closes so
auxiliary windows do not keep the application running.

Hosts must retain their QML engines and native render devices until shutdown
completes. Normal close/hide of the retained iVMS main window is tested; early
explicit deletion of engines/devices is not covered by the quit-event hook.
QCoreApplication.exit(), forced termination and interpreter fatal errors bypass
this handshake. aboutToQuit runs after native shutdown on the normal quit path.

The explicit install_shutdown_handler() and request_quit() APIs remain available
for existing hosts and specialized resource-lifetime handling. The install helper
now respects the host's last-window policy as well.
The C bridge reports states: 0 running, 1 stopping, 2 finalizing, 3 native finalization
returned. Qt shutdownFinished is emitted only after the final worker and pool drain.

## Ordering

1. Manager moves permanently to Stopping. Repeated requests are idempotent.
2. Core request_shutdown rejects new Player creation and governor claims;
   existing migration owners retain their token until completion/owner exit.
3. Drop manager-owned queued open results, quiesce VideoItems (audio/render/
   reconnect), and release PlayerHandle ownership. Qt's event queue contains
   result IDs, not strong Player references.
4. In-flight opens finish cooperatively; late results are discarded. The shared
   Player deleter submits destruction to the manager pool. Destruction includes
   stop/join and callback detach before freeing native Player. Worker captures
   are dropped before decrementing the job count.
5. When managed native count and job count are zero, and the pool is drained,
   a worker invokes player_global_try_deinit().
6. Core joins load_monitor, resets the governor/probes, deinitializes network
   and drains log export. No runtime lock is held across joins.
7. After that worker returns, emit shutdownFinished and allow application quit.

Core counts creation/destruction in flight as runtime users. Global init and
admission are serialized. try_deinit returns EBUSY while users remain instead
of freeing shared state. The legacy void deinit also refuses unsafe teardown.
request_shutdown does not free callers' raw pointers. Native clients must
stop/destroy them; a fresh C session can start after successful deinit.
A timed-out log writer leaves admission closed and finalization is retried.

## Diagnostics and limits

Manager logs begin/destroy/finalize/complete and periodically reports jobs and
managed native Players still pending. Core logs deinit and monitor stop/join.
A stuck driver/network join keeps shutdown pending; no thread is killed and no
live Player is freed after a timeout. The GUI event loop remains available
during worker joins; short existing PlayerLease locks still protect pointer
release. Unrelated Python thread pools are outside this manager.

The integration does not unload DLLs, destroy QML engines, or invalidate Qt GPU
devices early. Scene graph frame objects keep their own references until Qt
releases them. The core shared-device process-lifetime behavior is unchanged.

## Tests

- Native lifecycle: reject deinit with a live Player, reject creation after
  request_shutdown, repeated deinit, restart a native session.
- Manager tests: pending completion, in-flight job, retained Player reference,
  24 handles, direct quit and last-window close.
- Governor test: shutdown blocks new claims without stealing an existing token.
- test_qml_shutdown.py: installed SDK + PySide/QML + five video sources,
  last-window close, manager state and process exit.

The host bootstrap requires the matching complete rebuilt SDK. iVMS uses its
standard lib_3rdparty/player-plugin/windows package (or the existing flat-package
fallback). Deploy the Python bootstrap and both native DLLs together after the
old application process has exited. No environment override is needed.

From the player-plugin source directory:

    cmake --build build/windows --config Release --parallel 4
    cmake --install build/windows --config Release --prefix ../../player-plugin/windows

The integration test accepts an SDK directory as an explicit argument; that
test-only selection does not change the application's SDK lookup.


## Structure after the compatibility refactor

- `plugin/runtime/playermanager.*` owns native work, pending results and runtime
  teardown. It reports completion and does not decide whether Qt should quit.
- `plugin/runtime/applicationshutdown.*` automatically coordinates the Qt quit handshake.
- `plugin/api/plugin_api.*` is the exported C boundary used by the Python SDK.
- Python `bootstrap.py` prepares the SDK and configures engine import paths;
  `_package.py` describes the package and `_native.py` owns library handles/bindings.
- `lifecycle.py` retains the existing explicit shutdown API. The legacy opt-in
  API remains available, but the hook now respects the host last-window policy.
- `logging.py` exposes native logging without application-owned ctypes signatures.
  iVMS and the demo use this facade instead of binding the core DLL themselves.

`prepare()` is the explicit bootstrap entry point; `install()` remains compatible.
`RuntimeInfo` describes the package, with `PlayerRuntime` retained as an alias.
Automatic idle cleanup is not implemented. Normal Qt quit is now intercepted automatically;
Python no longer needs a Player-specific quit handshake once a PlayerHandle exists.

Validation:
```
python -B tests/test_python_sdk.py
ctest --test-dir build/windows -C Release --output-on-failure
```


## Plugin source layout

- `api/`: exported C ABI used by SDK bindings.
- `qml/`: VideoItem, the QML-facing visual type.
- `playback/`: PlayerHandle, per-player ownership and playback requests.
- `render/`: scene graph nodes, materials, textures, geometry and render clock.
- `audio/`: audio output and bridge integration.
- `runtime/`: shared native work management and application shutdown.
- `shaders/`: shader sources; resource paths remain unchanged.
- `CMakeLists.txt`: the single build/install definition for the QML module.

Internal includes are qualified from the plugin root, such as
`playback/playerhandle.h` and `runtime/playermanager.h`. No extra native
libraries or QML modules are introduced by the directory split.
