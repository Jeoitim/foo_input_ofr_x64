# foo_input_ofr (x64)

Native 64-bit OptimFROG (`.ofr` / `.ofs`) input component for **foobar2000 v2.x**, built with the official foobar2000 SDK and OptimFROG 5.100 x64 SDK.

## Features

- Native x64 decoding for OptimFROG Lossless (`.ofr`) and DualStream (`.ofs`)
- Streams through foobar2000's `file::ptr` (`OptimFROG_openExt`), supporting full Unicode paths and abort callbacks
- Reports accurate stream metadata (duration, sample rate, bit depth, channels, codec profile, encoder version, average bitrate)
- Real-time dynamic VBR bitrate reporting during playback (`decode_get_dynamic_info` / `info_set_bitrate_vbr`), smoothed via a 2-second sliding window + EMA (see [Technical Analysis](doc/dynamic_bitrate_analysis.md))
- Fast sample-accurate seeking
- APEv2 / ID3v1 tag reading and APEv2 tag writing/removal

## Prerequisites

- Visual Studio 2022 (or Build Tools 2022) with **MSVC v143 x64** C++ toolset and Windows 10/11 SDK
- Official **foobar2000 SDK** extracted to `deps\fb2k_sdk\` (download from <https://www.foobar2000.org/SDK>)
- Official **OptimFROG Win x64 5.100 SDK** extracted to `deps\optimfrog\` (download from <http://losslessaudio.org/Downloads.php>)

Expected directory layout:

```text
foo_input_ofr_x64/
├── foo_input_ofr.cpp
├── foo_input_ofr.vcxproj
├── deps/
│   ├── fb2k_sdk/
│   └── optimfrog/OptimFROG_Win_x64_5100/SDK/
└── build/Release_x64/
```

## Build

From a PowerShell prompt:

```powershell
$vsDev = "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\Tools\VsDevCmd.bat"
cmd.exe /c "`"$vsDev`" -arch=x64 -host_arch=x64 && msbuild foo_input_ofr.vcxproj /p:Configuration=Release /p:Platform=x64 /m /v:minimal"
```

Output binary: `build\Release_x64\foo_input_ofr.dll`

## Installation

Copy both files into your foobar2000 x64 user components folder (e.g. `<profile>\user-components-x64\foo_input_ofr\`):

1. `build\Release_x64\foo_input_ofr.dll`
2. `deps\optimfrog\OptimFROG_Win_x64_5100\SDK\Library\OptimFROG.dll`

Restart foobar2000 to load the component.

## License

- Component wrapper source (`foo_input_ofr.cpp`): MIT License (or personal use/maintenance)
- foobar2000 SDK: subject to the foobar2000 SDK License
- OptimFROG SDK & `OptimFROG.dll`: Copyright (C) Florin Ghido (free for non-commercial and commercial SDK integration)
