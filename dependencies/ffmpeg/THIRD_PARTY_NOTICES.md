# Third-party notices for the FFmpeg export profile

The published package downloads the FFmpeg 9.1 full shared build from its publisher instead (GPL version 3, see [what is delivered](../../docs/EXPORT.md#ffmpeg-what-is-delivered)). The rest of this file is for a package that builds and carries its own FFmpeg.

This inventory describes the optional export tool built by this manifest. The pinned FFmpeg port determines the FFmpeg license from the actual configure output and installs the matching license text. Distribute the resulting copyright files with the tool and its runtime libraries.

| Component | License or notice to accompany distribution |
| --- | --- |
| FFmpeg 8.1.2 (port revision 3), configured with GPL support | GPL-2.0-or-later for the selected configuration. Include the installed FFmpeg copyright file. |
| x264 and x265 | GPL-2.0-or-later. Include each library's separate notice and corresponding source. |
| SVT-AV1 | Include both upstream LICENSE.md and PATENTS.md, collected together by the port. |
| fastfeat (SVT-AV1 dependency) | Include the fastfeat port copyright file. |
| NVIDIA codec headers | Preserve the NVIDIA header notices shipped in the ffnvcodec port copyright file. |
| AMD AMF and Intel oneVPL | MIT. Include the respective amd-amf and libvpl port notices. |
| zlib | zlib license. Include the zlib port notice. |

The release build record includes the full set of installed port notices, including transitive dependencies. For an updated profile, reconcile that inventory with the files and statically linked code actually distributed. Preserve other project notices when incorporating this inventory into the release.

[Microsoft vcpkg baseline and build recipes](https://github.com/microsoft/vcpkg/tree/9e593bb18ea69cc5095e012465dcd675a822ed0d/ports/ffmpeg)
