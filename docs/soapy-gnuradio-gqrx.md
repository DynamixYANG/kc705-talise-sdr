# SoapySDR, GNU Radio and gqrx with the KC705 + ADRV9008

Verified on the host PC (Ubuntu 22.04, GNU Radio 3.10.1, gr-soapy, gqrx 2.15.8, SoapySDR 0.8.1) with the real board
over PCIe Gen2 x4 (FPGA 66c99bc, firmware v1.6), 2026-12-15. Driver options and rates: `docs/host.md`.

## 1. SoapySDR module

```sh
cmake -S . -B build -G Ninja -DKC705_BUILD_GUI=OFF -DKC705_BUILD_TALISE_CONFIG=OFF
ninja -C build kc705Support
sudo cp build/libkc705Support.so /usr/local/lib/SoapySDR/modules0.8/      # or: scripts/install-soapy-module.sh
SoapySDRUtil --find                      # driver = kc705, transport = pcie, dev = /dev/xdma0
SoapySDRUtil --probe="driver=kc705,transport=pcie"
```

Without sudo: `SOAPY_SDR_PLUGIN_PATH=$PWD/build`. SoapySDR refuses two modules with the same driver name, so an
older kc705 module in /usr/local hides the new one (error "duplicate entry for kc705"); replace it, or for tests
copy the .so with the string `kc705` renamed (the bench used `kc7x5`) and use `driver=kc7x5`.

The board has one ORx channel (antennas ORX1 / ORX2) and two Tx channels. Stream rates on PCIe x4:
ORx 61.44 / 122.88 / 245.76 MSPS, Tx 61.44 / 122.88 MSPS (`readSetting("stream_rates")`).
Measured ORx throughput (Python, 3 s each): 61.44 MSPS exactly real time, 0 overflows; 122.88 MSPS 115 MS/s with
overflow reports; 245.76 MSPS 157 MS/s (the XDMA completion threads limit the host).

Python: `examples/python/kc705_txrx_test.py` (Tx tone, ORx capture, strongest bin outside the DC offset),
`examples/python/kc705_burst_cw.py` (DDR3 loop playback that keeps running after the process exits; `--stop`).

### Two host bugs found and fixed on this bench (libkc705, commits 4f425c9 and the one tagged below)
1. About 1 in 5 ORx stream starts returned no samples: stopping a stream interrupts the receive thread's read, but
   the XDMA transfer it had queued still completes and takes the first packet (SOB) of the next stream; the driver
   dropped every packet before an SOB (45 000 packets in 1.5 s). Now after 64 packets without an SOB the ORx engine
   is flushed and started again (`RxStream::fetch`, `StreamStats::restarts`). 80 of 80 starts delivered data
   afterwards.
2. A Tx stream stopped with writes still queued hung the process in `io_destroy` (uninterruptible): the Tx engine
   was disabled first, so the H2C writes never completed. `TxStream::stop` now closes the link first.
   Also: do not load a DDR3 waveform while a looping playback runs (`BURST.CTRL`=2 stops it); the load stalls the
   H2C DMA the same way. `kc705_burst_cw.py` does this.

## 2. GNU Radio

Blocks (gr-soapy underneath, filled in for the board): `gnuradio/gr_kc705` Python package and two GRC blocks.

```sh
ln -sfn $PWD/gnuradio/gr_kc705 ~/.local/lib/python3.10/site-packages/gr_kc705
mkdir -p ~/.local/share/gnuradio/grc/blocks
ln -sfn $PWD/gnuradio/grc/*.block.yml ~/.local/share/gnuradio/grc/blocks/     # category [KC705 ADRV9008]
# for grcc / scripts: export GRC_BLOCKS_PATH=$PWD/gnuradio/grc
```

* `kc705_source(samp_rate, freq, gain, antenna, bandwidth, dev=..., orx_source="jesd|ramp|loopback", use_case, stream_args)`
* `kc705_sink(samp_rate, freq, gain, nchan, bandwidth, dev=..., use_case, stream_args)`; Tx gain is minus the attenuation.
* Setters while running: `set_freq`, `set_gain`, (source) `set_antenna`. Tx and ORx share the LO: last frequency wins.

Examples (`gnuradio/examples`):

| File | What it does |
|---|---|
| `kc705_tx_rx.grc` | Qt GUI: cosine to Tx1, ORx spectrum back (RF leakage), sliders for frequency, tone, Tx gain |
| `kc705_loopback_headless.py` | same without GUI, prints the tone frequency and level |

Result (61.44 MSPS, 2.4 GHz, Tx gain -10 dB): tone at +1.0003 MHz, 79.6 dB above the median floor; with no Tx
the strongest bin outside +-200 kHz is 11.8 dB (the ORx has a DC offset peak, about 80 dB, which is ignored).
Screenshot of the GRC example: `docs/img/grc-kc705-tx-rx.png`. With Tx and ORx running together at 61.44 MSPS the
GNU Radio console prints `sO` (ORx overflow reports) from time to time; the data keeps flowing.
RX-only at 61.44 MSPS in GNU Radio is real time with no overflow.

### Full-band OFDM / 5G NR loop at 122.88 MSPS (2026-12-26)

`gnuradio/examples/ofdm/kc705_ofdm_gui.py` loops a full-band waveform through the Soapy sink, receives it with the
Soapy source and shows Tx / ORx spectrum, waterfall, constellation, bit rate, loss, BER, EVM and the FPGA counters.

```
python3 kc705_ofdm_gui.py --sim --snr 45                 # without the board
python3 kc705_ofdm_gui.py --freq 3.2e9 --txgain 0 --rms 0.25 --log run.jsonl --shot run.png
```

The same loop, 256-QAM only, as a GNU Radio Companion flowgraph (its blocks are in `gnuradio/gr_kc705/nr_blocks.py`):

```
export GRC_BLOCKS_PATH=$PWD/gnuradio/grc PYTHONPATH=$PWD/gnuradio
export KC705_DEV=driver=kc705,transport=pcie             # optional, this is the default
gnuradio-companion gnuradio/examples/kc705_nr256_loop.grc # Run > Execute
```

Running on the bench (3.2 GHz, 122.88 MSPS). The Talise GUI is connected at the same time and only shows and controls the
configuration: GNU Radio owns the PCIe sample streams, so do not use Init, Capture or Receive Start / Stop meanwhile.

![Data window: spectra, waterfall, 256-QAM constellation, status panel](img/nr256-data-window.png)
![Flowgraph in GNU Radio Companion](img/nr256-grc-flowgraph.png)
![Talise GUI, Receive page](img/nr256-talise-gui.png)

The bench: host PC host (top), PCIe riser, KC705 (middle), ADRV9008 card (bottom).

<img src="img/bench-kc705-adrv9008.jpg" width="500" alt="KC705 with the ADRV9008 card and the host PC host">

* `--wave ofdm`: GNU Radio modem, 1024-QAM. `nr256` / `nr1024`: 5G NR 100 MHz, TM3.1a / TM3.1b style, uncoded. `nr256` is the default.
* The stream is continuous. Demodulation uses 2.1 ms pieces, so bit rate, loss and BER are sampled figures.
* The frequency setting of the Soapy driver does not re-run the calibrations. After a large change use the
  `LO_RETUNE` RPC with flags = 1 while no stream runs.
* Needs the driver from this branch: 64 KB payload per ORx packet and SSE2 sample conversion. The 115 MS/s limit in
  section 1 was measured before these changes.

Bench results, Tx1 through 20 dB to ORx1, ORx gain at its maximum:

| 256-QAM, Tx gain 0 dB, `--rms 0.25`, 3.2 GHz | 10 min | 5 min, after the snapshot fix |
|---|---|---|
| ORx rate, mean | 122.88 MSPS | 122.88 MSPS |
| ORx overflows / Tx underflows | 0 / 9 (one moment) | 0 / 0 |
| slots checked / error-free / lost | 8001 / 1597 / 43 | 2422 / 453 / 0 |
| BER | 2.4e-4 (torn snapshots included) | 5.0e-6 |
| EVM | -33.4 dB | -33.4 dB |

1024-QAM has the same EVM and a BER of 2.5e-3: it needs about -41 dB. The limit is the ORx noise. At 2.4 GHz the ORx also
picks up WiFi. Records: `docs/board-tests/2026-12-26-soapy-122m*/`.

## 3. gqrx

Device string (gqrx "Device string" field, gr-osmosdr Soapy source), input rate 61.44 MSPS:

```
soapy=0,driver=kc705,transport=pcie
```

Config used: `gnuradio/examples/gqrx-kc705.conf` (`gqrx -c gnuradio/examples/gqrx-kc705.conf`). 245.76 MSPS is
too much for the gqrx GUI on this CPU; 61.44 MSPS runs. To have a signal without a host Tx stream, start the
DDR3 loop first: `python3 examples/python/kc705_burst_cw.py` (10 MHz CW).

Result: gqrx opened the board, streamed 61.44 MSPS and showed the DC spike at the centre and the 10 MHz CW at
centre +10.000 MHz (`docs/img/gqrx-kc705-soapy.png`). Only one program can stream the ORx at a time.
