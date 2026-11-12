gpu_calibrate - GPU video capacity measurement
==============================================

What it measures: how many 4K30 HEVC and H.264 streams each GPU in this
machine can decode, and how many it can render, using the same code as the
VMS player. The result is a small report for tuning the player.

Before you start:
  - Close the VMS and other GPU-heavy applications (games, browsers with video).
  - Have at least 4 GiB of free RAM.
  - EXTRACT THE ZIP FIRST. Do not run it from inside the zip.

To run:
  - Double-click calibrate.cmd, or
  - from cmd:  calibrate.cmd --no-render
  It takes a few minutes; do not touch the machine meanwhile.

Send back:  result\report_*.txt

Video budget only (a few seconds, no clips, writes only the report):
  calibrate.cmd --video-budget-only
  For each GPU it reports how many video objects (decoders + video
  processors) one device that draws to a window holds before the driver
  removes it, twice: with the window on that GPU's own monitor, and on a
  monitor connected to another GPU. Some Intel drivers stop at about 30 in
  the second case only; a machine with one GPU shows "none on this machine"
  for it. Nothing appears on screen. It is also measured in a full run; it is
  never written to gpu_capacity.json.

Optional, from an administrator prompt (updates the installed VMS; an
administrator prompt starts in System32, so go to the extracted folder first):
  cd /d "<extracted folder>"
  calibrate.cmd --install "C:\Program Files\<VMS folder>"

Exit codes:
  0  every adapter measured and the file was written
  1  bad arguments, no adapter, a measurement failed, file not writable,
     or install failed / no player.dll found
  2  a clip is missing or unsuitable, or an entry was refused
  3  free RAM < 4 GiB: refused

If Windows says a DLL is missing, copy the whole folder, not only the exe.
