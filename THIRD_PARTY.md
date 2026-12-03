# Third-party material in psprecomp

psprecomp is MIT-licensed (LICENSE). This file lists the outside work it
contains or follows, and on what terms.

## Code derived from other projects

### uOFW -- src/hle/chnnlsv.c, include/psprecomp/chnnlsv.h

The PSP save-data cipher (the firmware's sceChnnlsv module) is written from
uOFW's reimplementation of it: https://github.com/uofw/uofw,
src/kd/chnnlsv/chnnlsv.c and chnnlsv.h (commit 28306bb5bd4f). uOFW credits
Hykem for most of the information. No key material is taken from it: keys
come from a file the user provides.

    Copyright (c) 2011, 2012 The uOFW team

    Permission is hereby granted, free of charge, to any person obtaining
    a copy of this software and associated documentation files (the
    "Software"), to deal in the Software without restriction, including
    without limitation the rights to use, copy, modify, merge, publish,
    distribute, sublicense, and/or sell copies of the Software, and to
    permit persons to whom the Software is furnished to do so, subject to
    the following conditions:

    The above copyright notice and this permission notice shall be included
    in all copies or substantial portions of the Software.

    THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
    EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
    MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
    IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY
    CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,
    TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE
    SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

### uOFW -- src/hle/atrac.c

sceAtrac3plus's model -- the ID slots the module starts with, the WAVE
header rules, how a buffer is classed, the frame arithmetic, how a streaming
buffer is read and refilled, the remaining-frame and stream-info answers,
the reset rule and the error codes -- follows uOFW's reimplementation of the
module: https://github.com/uofw/uofw, src/kd/libatrac3plus/libatrac3plus.c
(commit 28306bb5bd4f), under the uOFW notice above.

### pspsdk savedata samples -- src/hle/savecrypt.c

The savedata encryption steps (the order of the sceChnnlsv calls, the IV in
front of the data file, the file hash in SAVEDATA_FILE_LIST and the
SAVEDATA_PARAMS hashes and flags) are written from pspsdk's savedata
samples: https://github.com/pspdev/pspsdk, src/samples/savedata/encrypt
(encrypt.c, hash.c) and src/samples/savedata/decrypt (decrypt.c), by Jim
Paris and psp123, under pspsdk's BSD licence:

    Copyright (c) 2005 Jim Paris <jim@jtan.com>
    Copyright (c) 2005 psp123
    Copyright (c) 2005  adresd
    Copyright (c) 2005  Marcus R. Brown
    Copyright (c) 2005  James Forshaw
    Copyright (c) 2005  John Kelley
    Copyright (c) 2005  Jesper Svennevid
    All rights reserved.

    Redistribution and use in source and binary forms, with or without
    modification, are permitted provided that the following conditions
    are met:
    1. Redistributions of source code must retain the above copyright
       notice, this list of conditions and the following disclaimer.
    2. Redistributions in binary form must reproduce the above copyright
       notice, this list of conditions and the following disclaimer in the
       documentation and/or other materials provided with the distribution.
    3. The names of the authors may not be used to endorse or promote products
       derived from this software without specific prior written permission.

    THIS SOFTWARE IS PROVIDED BY THE AUTHORS ``AS IS'' AND ANY EXPRESS OR
    IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES
    OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED.
    IN NO EVENT SHALL THE AUTHORS BE LIABLE FOR ANY DIRECT, INDIRECT,
    INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT
    NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
    DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
    THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
    (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF
    THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

## Facts taken from reference material (no code copied)

Numbers, structure layouts and protocol formats only; each use is cited in
the file that uses it and listed in docs/PPSSPP_CLEANUP.md.

| Source | Licence | Used for |
|---|---|---|
| uOFW (https://github.com/uofw/uofw), include/video/lib_mpeg.h | MIT | sceMpeg's error codes (src/hle/mpeg.c) |
| ITU-R BT.601 | standard | sceMpegAvcCsc's YCbCr to RGB factors |
| PSP2i's own movies and player code | -- | the PSMF details and the YCbCr / Csc / Detail calls pspsdk does not describe (src/hle/mpeg.c) |
| pspsdk (https://github.com/pspdev/pspsdk) | BSD-style | GE command numbers and argument packing (sceGu; sceGuFog for FOG1 / FOG2 / fog colour), SceUtilitySavedataParam, pspchnnlsv.h, pspatrac3.h, pspmpeg.h, pspkerror.h; the ad hoc calls, their arguments and matching events (pspnet_adhoc.h, pspnet_adhocctl.h, pspnet_adhocmatching.h; src/hle/adhoc.c) |
| RPCS3 (https://github.com/RPCS3/rpcs3) | GPL-2.0 | NP matching 2 event and error numbering (no code; the matching code has since been removed) |
| pspautotests (https://github.com/hrydgard/pspautotests) | none given | behaviour recorded on hardware (FPU conversions, VFPU vmmul; ad hoc PTP's 0x80410709 / 0x80410718, which PSP2i itself checks at 0x08B886FC / 0x08B88CA4), cited only; none of its data is copied |
| Firmware function names (src/hle: the name each NID is the SHA-1 of) | -- | pspsdk's headers and stubs for 331 of the 370; uOFW's sources for 8 (the mutex calls, sceKernelGetModuleId, sceKernelSetCompilerVersion, sceRtcGetCurrentNetworkTick); pspautotests' declarations for 31 (the __sceSas calls, sceMpegAvc*YCbCr*, sceMpegAvcCsc, sceMpegAvcDecodeFlush, sceMpegGetUserdataAu, sceMpegQueryUserdataEsSize). A name is a fact; tests/test_hle.c checks every NID against SHA-1 of its name |
| newlib errno.h, 4.4BSD sys/socket.h | BSD-style | errno values, socket option numbers |
| Howard Hinnant, "chrono-Compatible Low-Level Date Algorithms" (http://howardhinnant.github.io/date_algorithms.html) | public domain | days_from_civil / civil_from_days in src/hle/system.c |
| uOFW include/sysmem_user.h | MIT | the block types 3 / 4 (SCE_KERNEL_SMEM_LOWALIGNED / HIGHALIGNED) in src/hle/sysmem.c |
| Khronos OpenGL ES 1.1 | specification | the GE lighting model; linear fog and its order after texturing |
| ISO/IEC 13818-1, 14496-10 | standards | MPEG program stream and H.264 parsing |
| FIPS-197, NIST SP 800-38A, RFC 4493, FIPS 180-4 | standards | AES, CBC, CMAC, SHA-1 (tools/allegrexrecomp/crypto) |

PPSSPP (GPLv2+) is used only as an external program to compare against
(docs/ORACLE.md); no code from it is copied, linked or vendored.
