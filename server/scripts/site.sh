#!/bin/bash
# The public website (site/site.py) on http://127.0.0.1:10092, restarted if it exits. start.sh starts this as mnr-server;
# nginx serves it as https://mnr.quackcraft.net (site/nginx.conf). Settings: site/site.env (see site.env.example).
D=/home/mnr-server/srv/site
cd "$D"
while true; do
    python3 "$D/site.py" >> "$D/site.log" 2>&1
    echo "[restart] site exited ($?), restarting in 5 s" >> "$D/site.log"
    sleep 5
done
