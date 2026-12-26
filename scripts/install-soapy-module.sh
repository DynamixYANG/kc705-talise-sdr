#!/bin/bash
# SPDX-License-Identifier: MIT
# Install the freshly built kc705 SoapySDR module over the one in /usr/local (keeps a .bak copy once).
set -e
SRC=${1:-$HOME/work/soapy-gr-build/libkc705Support.so}
DST=/usr/local/lib/SoapySDR/modules0.8/libkc705Support.so
[ -e "$DST.bak-orig" ] || sudo cp -a "$DST" "$DST.bak-orig"
sudo cp "$SRC" "$DST"
ls -l /usr/local/lib/SoapySDR/modules0.8/
echo; echo "Done - this window closes in 5 s"; sleep 5
