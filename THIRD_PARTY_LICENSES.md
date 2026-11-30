# Third-party code

| Component | Where | License |
|---|---|---|
| G.722 codec, by Steve Underwood (from SpanDSP, via Asterisk `codecs/g722`) | `third_party/g722/` | Public domain, see the file headers |
| GSM 06.10 `libgsm` 1.0.22, by Jutta Degener and Carsten Bormann | `third_party/gsm/` | Permissive, see `third_party/gsm/COPYRIGHT` |
| libopus 1.5.2 | fetched and built by `scripts/deps.sh` | BSD 3-clause, Xiph.Org and others |
| RNNoise 0.2 and its model (noise removal) | fetched and built by `scripts/deps.sh`; `third_party/rnnoise/os_support.h` is ours | BSD 3-clause, Jean-Marc Valin, Xiph.Org, Amazon, Mozilla and others |
| Schwung `plugin_api_v1.h` | `src/dsp/` | From charlesvestal/schwung |
| CA certificates (Debian `ca-certificates`) | copied into the package at build time | MPL 2.0 |

Movestar runs the `curl` that Schwung installs on the device; it is not shipped.
