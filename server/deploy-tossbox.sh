#!/bin/bash
# Redeploys core + server to the production TossBox container "stitchscan" (native, systemd).
set -e
T="python3 $HOME/.claude/skills/tossbox/scripts/tb.py"
cd "$(dirname "$0")/.."
$T push stitchscan ./core/ /home/tossbox/src/core/
$T push stitchscan ./server/ /home/tossbox/src/server/
# build outside the pushed tree (a pushed local core/build would carry a foreign CMake cache)
$T ssh stitchscan 'set -eo pipefail; cd ~/src && rm -rf core/build && cmake -S core -B ~/build-core -DCMAKE_BUILD_TYPE=Release >/dev/null && cmake --build ~/build-core -j3 | tail -1
  sudo install -m755 ~/build-core/stitchscan-cli /usr/local/bin/
  sudo cp server/app.py server/requirements.txt /opt/stitchscan/ && sudo /opt/stitchscan/venv/bin/pip install -q -r /opt/stitchscan/requirements.txt
  sudo systemctl restart stitchscan && sleep 2 && systemctl is-active stitchscan'
