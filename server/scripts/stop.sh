#!/bin/bash
# Stop the private server (Bombd, PLGarage, the loops). Run as root.
pkill -f "bombd-loop.sh|backup-loop.sh"; pkill -f "bombd-app/Bombd"; pkill -f "GameServer.dll"
# Wait until they have exited: PLGarage takes a few seconds, and they run outside the unit's cgroup (su), so systemd
# doesn't wait for them. A start right after (systemctl restart) would otherwise see the old PLGarage still exiting and
# skip starting it. After 30 seconds, kill what's left.
for i in $(seq 30); do pgrep -f "bombd-app/Bombd|GameServer.dll" > /dev/null || exit 0; sleep 1; done
pkill -9 -f "bombd-app/Bombd|GameServer.dll"; sleep 1
