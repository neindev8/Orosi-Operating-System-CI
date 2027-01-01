# Provenance

The source baseline is LeewayOpenSoftware/Orosi b778f36d01e1, base/applications/winver. baseline.sha256 inventories all original files. The independent implementation uses the existing Orosi name normalization, NT reporting and localization conventions. The original MIT sources credit Thamatip Chitpong (2025) and Ahmed ARIF (2026). The additional C++ implementation, tests and integration scripts are distributed under GPL-3.0-or-later. See COPYING.

## Artwork

The wordmark belongs to Orosi / Leeway Open Software. Retain the owner's artwork and trademark attribution in distributions. The source is the reference artifact shell32.dll.mun (winver build wv-cb9c0162ad7, amd64), SHA-256 b2769bc41ff7d484017841405c7b55010e723d71574d7a413d87a4a4bdb5998f. The handover uses only Orosi RT_BITMAP 135, a 522 × 96 premultiplied bitmap. Each bottom-up alpha sample is rounded to the nearest of 16 levels. Adjacent pixel pairs are run-length encoded using standard GDI BI_RLE4 scanlines. The resulting resources/orosi.rle SHA-256 is 47db5c2bf560da5afedc2519a5a246636a053eb4152bf2ebb1cc016f7c48f7f2. The unmodified asset hash can be verified against the packaged manifest. The light foreground is the source wordmark color, #008DE0. The palette changes with dark and high-contrast settings.

## Integration references

The build metadata contracts are defined by sdk/include/reactos/buildno.h.cmake, lbi.h.cmake and version.rc at the baseline revision. The shell32 About resources and wine/shell32_main.c document the original wordmark, author credits and local license action. Windows 11 supplies comparison measurements, system metadata, fonts and native controls. The handover contains no Windows reference executable or Microsoft graphics.

[Orosi source revision](https://github.com/LeewayOpenSoftware/Orosi/tree/b778f36d01e1)


## MIT notice for inherited localization and identity conventions

Copyright 2025 Thamatip Chitpong. Copyright 2026 Ahmed ARIF.

Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated documentation files (the "Software"), to deal in the Software without restriction, including without limitation the rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons to whom the Software is furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
