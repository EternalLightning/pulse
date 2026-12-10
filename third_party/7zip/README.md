# Bundled 7-Zip runtime

Official 7-Zip 26.06 (x64), extracted from the upstream installer at
https://www.7-zip.org/a/7z2606-x64.exe. Pulse runs the bundled command-line
runtime directly for archive operations.

Installer SHA256: `9B697F65ECC2D9B0152F5EE96D72DDE522A7827690349D9307935DACF40F42EC`

| File | SHA256 |
| --- | --- |
| 7z.exe | `DC0493429FE28136FCB177A0E77C9875CBB3B0BFF5F2F8EEBA4DF302E98CEF76` |
| 7z.dll | `500DB9EB17F3C21B729BA41DD02ECFE1823DA05028C7E4BA129084CC74CC364E` |

See [License.txt](License.txt) for GNU LGPL and unRAR license restrictions.
The upstream source is available at https://www.7-zip.org/download.html.
Pulse starts this executable directly with hidden windows, argument quoting,
UTF-8 output, and EOF on standard input. The executable and DLL accompany
releases in `7zip/`.

## License texts and corresponding source

Licensing material added by EternalLightning for this independent Pulse
distribution; the upstream runtime binaries and License.txt are unchanged.
The full LGPL 2.1 and GPL 2 texts are included as
`LGPL-2.1-or-later.txt` and `GPL-2.0-or-later.txt` (copied from the SPDX
license-list-data text directory). The BSD and unRAR notices remain in
`License.txt`.

The official corresponding source archive for the bundled 26.06 runtime is
included unmodified as `7z2606-src.7z`, obtained from
https://github.com/ip7z/7zip/releases/download/26.06/7z2606-src.7z. Both Pulse
packaging paths include it alongside the runtime and license texts.
Extract this archive with 7-Zip to obtain the upstream source and build files.
Archive SHA-256: `E0364D39E8208557D939472C9A12D02ED1C12F45CA402E3B408BCAA63B36DD93`.
Its `C/7zVersion.h` identifies version 26.06, matching the bundled runtime.
