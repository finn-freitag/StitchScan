#!/bin/bash
# Redeploys core + server to the production TossBox container "stitchscan" (native, systemd).
set -e
T="python3 $HOME/.claude/skills/tossbox/scripts/tb.py"
cd "$(dirname "$0")/.."
$T push stitchscan ./core/ /home/tossbox/src/core/
$T push stitchscan ./server/ /home/tossbox/src/server/
$T ssh stitchscan 'set -e; cd ~/src && cmake -S core -B core/build -DCMAKE_BUILD_TYPE=Release >/dev/null && cmake --build core/build -j3 | tail -1
  sudo install -m755 core/build/stitchscan-cli /usr/local/bin/
  sudo cp server/app.py server/requirements.txt /opt/stitchscan/ && sudo /opt/stitchscan/venv/bin/pip install -q -r /opt/stitchscan/requirements.txt
  sudo systemctl restart stitchscan && sleep 2 && systemctl is-active stitchscan'
