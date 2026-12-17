# Third-party dependencies

- nlohmann/json 3.11.3 single header and MIT license in `json/`.
- miniz 3.0.2 decompression sources and license in `miniz/`.
- cpp-httplib 0.69.0 header, MIT license and pinned upstream hashes in `httplib/`.
  The Windows worker uses its HTTP server for the loopback browser sign-in return.
- MsQuic 2.6.5: Linux headers, MIT license, notices and upstream file hashes in
  `msquic/`.
  `tools/Get-MsQuic.ps1` verifies the separately pinned Windows 2.6.4 OpenSSL NuGet
  package and extracts its matching Windows headers, library and runtime.
  Linux uses the system `libmsquic` 2.6.5 package and OpenSSL Crypto.
- Windows packages use a SHA-256 pinned subset of the Python 3.13.11 embeddable
  distribution for private resource preparation. The runtime includes its
  original LICENSE.txt. See tools/stage_preparation.py for the archive and files.

The manifests use `files` for local SHA-256 checks and `upstream_files` for the
original upstream hashes. Vendored text files omit trailing whitespace.