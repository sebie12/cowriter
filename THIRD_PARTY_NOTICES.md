# Third-Party Notices

## DeepSeek Harness

Cowriter's interface design (window frame, sidebar, conversation layout, composer, model selector, settings shell, icons and theme tokens) is adapted from DeepSeek Harness UI packages. The first, React version adapted their presentation layer directly; the native app in `desktop/` carries that design over.

MIT License

Copyright (c) 2026 DeepSeek

Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated documentation files (the "Software"), to deal in the Software without restriction, including without limitation the rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons to whom the Software is furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

## Desktop app dependencies

The native app in `desktop/` is built on [GPUI Kit](https://gpui-kit.com) (`gpui-kit`, which bundles GPUI from the Zed editor and gpui-component), licensed under the Apache License 2.0. Its other Rust dependencies (`latex-rust`, `markdown`, `ureq`, `jiff`, `serde`, `dirs` and their dependencies) are under the MIT, Apache 2.0 or Unlicense licenses; each crate's license text ships with its source, listed in `desktop/Cargo.lock`.

## Fonts

The bundled fonts in `desktop/assets/fonts/` (SN Pro, Atkinson Hyperlegible, Miniver) are licensed under the SIL Open Font License 1.1; each folder holds its `OFL.txt`.
