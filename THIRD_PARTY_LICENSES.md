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

Movestar itself is under the MIT license in `LICENSE`.

## Schwung `plugin_api_v1.h`

```
MIT License

Copyright (c) 2025-2026 Charles Vestal

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```
