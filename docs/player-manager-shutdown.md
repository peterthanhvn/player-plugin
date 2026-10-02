# PlayerManager shutdown

PlayerManager in plugin/playermanager.{h,cpp} owns the I/O pool, counts native
Players/jobs, and owns pending open-result callbacks. PlayerHandle subscribes
to shutdown and delegates create/destroy/job submission to the manager.
The manager is process-wide, not per QML engine. Its tiny QObject survives to
process exit; explicit shutdown joins native work and leaves the pool empty.

## Host integration

After constructing QApplication/QGuiApplication, call
player_plugin.install_shutdown_handler() on its GUI thread.
This opt-in hook disables automatic last-window quit, handles lastWindowClosed,
and intercepts normal QEvent::Quit. The event loop keeps running until teardown
finishes; aboutToQuit handlers run afterward. iVMS, the trial app and SDK examples
install this hook. QCoreApplication.exit(), forced termination and interpreter
fatal errors bypass this handshake and are not supported orderly exit paths.

For a main window owning QML/D3D resources, ignore its closeEvent and call
player_plugin.request_quit() first. iVMS and the trial app use this path to keep
windows/devices alive while opens and destruction drain. The last-window hook
is a fallback for other hosts, not a replacement for device lifetime ownership.

The native bridge exports player_plugin_install_shutdown_handler(),
player_plugin_begin_shutdown(), and player_plugin_shutdown_state().
State values: 0 running, 1 stopping, 2 finalizing, 3 native finalization returned.
The Qt shutdownFinished signal is emitted only after the final worker returned
and the pool drained. Python should normally use the install hook, not poll
the bridge to decide when to free Qt.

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
