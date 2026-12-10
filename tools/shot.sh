#!/bin/bash
# tools/shot.sh out.png -- screenshot of the headless test display (tools/run.sh)
import -display :93 -window root "${1:?out.png}"
