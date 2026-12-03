# PPSSPP cleanup

Goal: nothing in psprecomp relies on PPSSPP (upstream or any fork) for its
behaviour, layouts, constants or wire formats. Each item is re-derived from a
source psprecomp may use (see README, "Relationship to Other Projects"):

1. the game's own code and behaviour (PSP2i's EBOOT: what it passes, what its
   handlers read -- addresses cited in the code),
2. uofw (MIT), pspsdk (BSD), pspautotests' hardware-recorded results,
3. public specifications (MIPS32, S3TC), RPCS3's PS3 headers for NP
   numbering, the RPCN server source for its protocol, packet captures of
   other clients,
4. upstream PPSSPP only as a last resort, and said so where it is used.

Licenses. Every source's license is checked before it is used, and only
facts are taken (numbers, layouts, protocol formats) -- never code or text:
- pspsdk: BSD-style (tools/PrxEncrypter is GPL-3.0 and not used); uofw: MIT.
- pspautotests: no license (LICENSE.txt is a placeholder). Its recorded
  hardware behaviour may be cited; none of its test data is copied -- our
  tests use their own values.
- RPCS3: GPL-2.0; RPCN: AGPL-3.0. Facts only, license noted where used.
- psx-spx: no license and, by its maintainers' account, derived from Sony's
  confidential documents: not used.

Ad hoc and RPCN (infrastructure) play were removed (2026-10-27): the
network rows below are gone from the code, and from git history where they
were based on Komak57/ppsspp. The aemu ad hoc server source is not used.

Using PPSSPP as an external oracle (docs/ORACLE.md: run as a separate process
and compared against) is not reliance and stays.

| Where | Was based on | Re-derived from | Status |
|---|---|---|---|
| src/hle/net_sock.c constants | Komak57/ppsspp NetInetConstants.h | newlib errno, 4.4BSD socket.h, PSP2i's socket/setsockopt calls | done; its player-to-player streams removed |
| src/hle/np2.c events, layouts, errors | Komak57/ppsspp sceNp2 | PSP2i's matching2 handlers; RPCS3 sceNp2.h / sceNp.h (GPL-2.0, numbers only) | removed (ad hoc and online dropped; offline.c answers the imports) |
| src/hle/np.c NP / auth error codes | (no source given) | PSP2i's checks, RPCS3 sceNp.h | removed (ad hoc and online dropped; offline.c answers the imports) |
| src/hle/http.c (comment) | credits a fix in Komak57/ppsspp | describe the technique only | done |
| src/hle/net.c, net_sock.c, http.c, include/psprecomp/net.h (whole files) | written for the online mode while Komak57/ppsspp was the reference (4-10 Oct) | -- | removed 2026-11-01: offline.c answers the network imports (pspsdk pspwlan.h / psputility.h: the WLAN switch reads on for the website, the network dialog ends with an error) |
| src/hle/threadman.c posted calls | written for the NP / Apctl callbacks of that work | -- | removed 2026-11-01 (no callers left) |
| offline.c names (sceUtilityPsn*, sceNetAdhocDiscover*) | not in pspsdk or uOFW | -- | removed 2026-11-01: registered unnamed |
| include/psprecomp/recomp_rt.h float -> word | "as PPSSPP does" | pspautotests tests/cpu/fpu/fpu.expected (test_runtime matches it) | done |
| src/vfpu.c vtfm / vmmul order | PPSSPP Int_Vtfm / Int_Vmmul | behaviour recorded on hardware (pspautotests vfpu/matrix, cited, no data copied) and the instruction's encoding; test_vfpu checks it with its own data; PSP2i's vhtfm sites | done |
| src/hle/gpu.c DXT 565 expansion | "as PPSSPP does" | S3TC layout, PSP2i's billboard; widened as our c5650 | done |
| src/hle/sascore.c VAG flags, ADSR packing | PPSSPP VagDecoder / sceSas | PSP2i: its SetSimpleADSR call (08DE02B8: 0x000F / 0x5FC0, an on/off gate), its looping and one-shot sounds; every simple-ADSR field (rates incl. release 29 / 30, levels, curves, the bit-13 refusal) from pspautotests' hardware run of sascore/setadsr, the bent curve from sascore/adsrcurve | done (the conversion was still PPSSPP's SetSimpleEnvelope until 2026-11-15; rewritten from the hardware results, same values) |
| src/hle/utility.c crypt mode, GETSIZE layout | PPSSPP DetermineCryptMode / GetSizes | pspsdk psputility_savedata.h; pspsdk savedata samples (BSD): mode 3 with the game's key, 1 without; flags 0x01 / 0x21 | layout done; the secureVersion -> mode table removed (no source); flags 0x41 -> mode 5 still needs a source (the file hash checks it) |
| src/hle/chnnlsv.c save cipher (new) | -- | uOFW src/kd/chnnlsv (MIT, notice kept; THIRD_PARTY.md); keys from the user's key file | done, built, tested with made-up keys (tests/test_savecrypt.c) |
| src/hle/savecrypt.c savedata steps (new) | -- | pspsdk src/samples/savedata encrypt / decrypt (BSD, Jim Paris and psp123; notice kept, THIRD_PARTY.md) | done for modes 1 and 3 (read and write); mode 5 read only. Mode 5's SAVEDATA_PARAMS hashes need a hardware-made save: port/tools/save_check, with the user's keys |
| include/psprecomp/hle.h, utility.c wording | "interchangeable with PPSSPP" | reword | done |
| include/psprecomp/ge_vertex.h lighting reference | PPSSPP software transform | pspsdk sceGu (BSD: command numbers, argument packing), OpenGL ES 1.1 lighting model | done, except the attenuation cap at 1 and the shade-map formula (no source yet) |
| src/hle/atrac.c (rewritten 2026-11-03) | PPSSPP sceAtrac / AtracCtx2 | uOFW src/kd/libatrac3plus/libatrac3plus.c (MIT, 28306bb: ID slots, WAVE rules, buffer states, frame arithmetic, ring reading, remaining frames, stream info, reset, error codes); pspsdk pspatrac3.h (BSD: names); the decoding is the host codec | done: old file deleted unread, new one written from these |
| src/hle/mpeg.c (rewritten 2026-11-03) | PPSSPP / Komak sceMpeg | pspsdk pspmpeg.h (BSD: calls, ring / AU / mode layouts, pixel formats); uOFW include/video/lib_mpeg.h (MIT: error codes); ISO/IEC 13818-1, 14496-10; ITU-R BT.601 (colour factors, derived in the comment); PSMF facts from the game's 40 movies (port/testwork/psmf_check.py); the undocumented YCbCr / Csc / Detail calls from PSP2i's player 0x08DA5C04-0x08DA8200; sizes, YCbCr layout, alpha our own | done: old file deleted unread, new one written from these |
| src/hle/p2p.c, net_sock.c P2P streams | Komak57/ppsspp RPCNSigAgent, SocketManager | packet captures of PPSSPP players | removed (ad hoc and online dropped; offline.c answers the imports) |
| src/hle/adhoc.c, adhoc_matching.c | Komak57/ppsspp sceNetAdhoc | captures (aemu not used) | removed (ad hoc and online dropped; offline.c answers the imports) |
| tests/test_hle.c (comment) | credits the Komak fix | reword | done |
| tests/test_p2p.c, test_adhoc.c (comments) | as the code above | follow the code | removed (ad hoc and online dropped; offline.c answers the imports) |
| include/psprecomp/net.h mode names (PPSSPP_DIRECT / _RELAY) | naming only | rename once adhoc is redone | removed (ad hoc and online dropped; offline.c answers the imports) |

## Verification (2026-10-27)

Two checks beyond keyword search, both repos:

1. Code similarity against upstream PPSSPP's source (hrydgard/ppsspp master,
   2,303 C/C++ files including its ext/ third-party code; read only to detect
   copying). Every file tokenised without comments; 30-token runs
   fingerprinted with identifiers kept and with every identifier replaced
   (copying survives renaming), shared runs grouped into regions. Shaders
   embedded in strings were extracted and compared with PPSSPP's
   assets/shaders (12-token runs); Android Java against its android/ code.
   Result: no copied code. Shared regions are table / enum / switch shapes
   against unrelated files (udis86 tables, imgui, glew), and facts and idioms
   (MIPS register names, RFC 1951 DEFLATE tables, matrix arithmetic, a hex
   parser, the WSA -> errno switch -- a different set and order from
   PPSSPP's). The post-processing FXAA (port present.c, gl_ge.c) was
   accepted here as "the same lineage as PPSSPP's fxaa.fsh, not its code":
   wrong -- see the correction of 2026-11-03 below.
2. History: every version of every source file reachable from any ref of
   both repos (1,029 versions) through the same scan; no region beyond those
   of the current files, except the old vendored mbedTLS (Apache-2.0, with its
   licence; removed), whose md5/sha1 match PPSSPP's PolarSSL-derived copies.
   No scrubbed path on any ref; GitHub's refs equal or behind the local ones.

Not checkable by these scans: the Komak57/ppsspp fork (never opened, by
rule). Everything taken from it was removed or scrubbed.

ATRAC decoder DLL (PSP2I_Recomp port/atrac_dll): no longer PPSSPP's
ext/at3_standalone. It builds FFmpeg's own decoder files from the FFmpeg
release tag n5.1.4 (LGPL-2.1+; the configure step refuses any file without
FFmpeg's LGPL notice) with this project's own compat layer (compat/,
at3_export.c). Checks: all 33 fetched files carry the LGPL notice, none GPL;
the compat layer's token / line scan against PPSSPP finds only FFmpeg's API
names and values and one-line idioms (FFABS, FF_ARRAY_ELEMS, ...) that
at3_standalone itself took from FFmpeg. Output on the game's music is
sample-identical to the old DLL's.

## Correction (2026-11-03)

- **Post-processing removed.** The FXAA in port present.c / gl_ge.c, added
  2026-10-25 (while the Komak fork was still consulted), was PPSSPP's
  assets/shaders/fxaa.fsh step for step with renamed variables: the same
  corner taps, luma weights, dir formula, reduce (1/32, floor 1/128), span
  clamp 8, 1/3 / 2/3 taps and A/B test. That shader is itself "grabbed from
  Processing", adapted from the Horde3D wiki: no clear licence either way.
  The 10-27 scan missed it (renamed identifiers, under the 12-token run).
  All of the post-processing (scaling filters, anti-aliasing, sharpen,
  scanlines, brightness, saturation; postfx.c / postfx.h and the GRAPHICS
  page items) was removed; the frame is drawn plain.
- **Hex parsers.** The "hex parser" accepted above as an idiom: keys.c's
  hexval was a 60-token exact match of PPSSPP sceNet.cpp (and FFmpeg);
  chnnlsv.c's hex16 the same range-check chain, below the threshold. keys.c
  went with the recompiler's unfinished EBOOT decryption (decrypt / kirk1,
  crypto/kirk.c, crypto/cmac.c, tests/test_kirk.c, docs/DECRYPT.md);
  hex16 was rewritten (digits gathered, then paired, by table lookup).
- **psdevwiki (GFDL).** docs/psp_keys.example.txt pointed users to
  psdevwiki for KIRK key values; the pointer is gone. No psdevwiki content
  was ever in either repo.

## Eight-kind check (2026-11-03, port/testwork: simscan_list, verify_regions, shaderscan, funcsim, constscan, blame_buckets, ref_reads, counterparts, namescan, binscan)

1. Copied text, 20-token runs vs PPSSPP and all Komak branches, every region
   with a true run of 15+ raw / 25+ normalised read: facts and idioms, and
   the PGF glyph decoder (below).
2. Shader / string text (shaders in C strings vs PPSSPP's assets and string
   literals): idioms only.
3. Function structure (order-insensitive 6-grams per function): VFPU
   register addressing (below); Hinnant's public-domain date algorithms
   (now cited); matrix and quaternion formulas (canonical).
4. Constants in PPSSPP/Komak but in no clean source: game NIDs (all in the
   game's import table), pspsdk struct offsets (recomputed), and devctl
   0x02025801 (below).
5. Provenance: 47,390 current lines = 10,679 upstream (sp00nznet) + 29,630
   ours before 10-27 + 7,081 after. Transcripts: Komak's sceMpeg (10-10
   00:56) and sceAtrac / AtracCtx / AtracTrack (10-10 11:33) were read while
   mpeg.c and atrac.c were written; Komak's GLRenderManager.h (10-25) for
   the GE thread's design (no shared code found).
6. Binaries / packages (own strings scanner, verified on a known string):
   FinalBuild clean. prod/ (psp2i.exe 10-27, psp2i_atrac.dll 10-19, prod.7z
   / psp2i.7z with GPL FFmpeg) and prod/Nights-fix.zip (psp2i.exe 10-26) are
   pre-cleanup builds; FinalBuild/modern_server.exe a leftover.
7. Citations: gpu.c's vertex scale and utility.c's "<>" rule cited an
   unnamed reference (PPSSPP): now marked unsourced.
8. Counterparts (each firmware function vs PPSSPP's for the same NID; steps
   and constants) and PPSSPP-specific names: atrac.c and mpeg.c (below);
   sysmem.c's PSP_SMEM_LowAligned / HighAligned (PPSSPP's names).

Fixed:
- font.c psp_pgf_decode: PPSSPP's PGF RLE loop (PGF.cpp: "basically a C++
  take on JPCSP's font code", GPL-3) -> own two-pass decoder (test_font).
- vfpu.c regs_compute (upstream) and emit.c vfpu_lanes: the shape of PPSSPP's
  GetVectorRegs -> table-driven; regenerated game code byte-identical.
- iofilemgr.c: devctl 0x02025801 (PPSSPP's "4 = ready"; unused by PSP2i)
  removed.
- sysmem.c: block types 3 / 4 named as uOFW (sysmem_user.h, MIT).
- system.c: Hinnant cited (public domain).

Open (need a rewrite from clean sources -- the user's call):
- **src/hle/atrac.c: derived from PPSSPP's AtracCtx2.cpp** (remain_looped is
  ComputeRemainFrameLooped line by line; loop_end_file_offset /
  stream_file_off / end_of_frame are its names). Treat the whole file as
  derived.
- **src/hle/mpeg.c: derived from PPSSPP's / Komak's sceMpeg.cpp**
  (sceMpegInitAu's branches, AvcQueryYCbCrSize's (w/2)*(h/2)*6+128,
  sceMpegCreate's constants, ...). Treat the whole file as derived.
- Unsourced facts: the vertex fixed-point scale (gpu.c comp), the "<>" save
  name rule (utility.c), plus the earlier list (sascore rates 29/30,
  ge_vertex attenuation cap, mpeg error codes, savecrypt modes).
- prod/ and Nights-fix.zip: rebuild or delete (not to be shared as they are).

## atrac.c / mpeg.c rewrite (2026-11-03)

Both old files were deleted without reading their bodies and written again:
atrac.c on uOFW's libatrac3plus model (MIT), mpeg.c from pspsdk, uOFW's
error codes, the standards, the game's movies and the game's own player.
Checks on the new files (port/testwork/newcheck_*):
- copied text (simscan, K 20 and 12, ref_ppsspp and komak_union): raw
  matches are the ATRAC3plus GUID (a format constant, from uOFW and in the
  game's files) and generic lines; sceMpegAvcCsc's range loop had
  PPSSPP's MpegCscRangeScalar shape (sy / sx) -- restructured; the
  4-word range read is the game's layout.
- structure (funcsim): highest 0.38 (vs a wolfSSL function), nothing from
  PPSSPP's ATRAC / MPEG code above 0.12.
- same-NID counterparts: constants 0 except layout offsets (+12, format 3);
  steps <= 0.53 on 5-line wrappers (handle check, error, return).
- constants (constscan): 1192 / 1634, BT.601 in 10-bit fixed point, derived
  in mpeg.c's comment.
- names (namescan): none from PPSSPP.
- provenance: no reference read between last night's check (19:50 UTC) and
  the writes (22:20 / 22:24 UTC); PPSSPP opened afterwards only to inspect
  scan hits.
- real data: tests/test_hle.c PSPRECOMP_TEST_AT3 (104 sampled game tracks:
  every frame to the codec in order, loops at uOFW's frame) and
  PSPRECOMP_TEST_PSMF (all 39 movies: picture / audio counts equal
  psmf_check.py's, timestamps, ring empty at the end).

## Licence check 2026-11-15 (port/testwork/lic1115)

Scope: every file the three repos would publish (main, psprecomp,
psp2i_atrac; tracked and new): 156 C/C++ files, 8 other. Komak's fork is not
compared any more: it only matters for PSN code, and none is left (offline.c
lists the game's PSN imports and refuses them).

1. Copied text, 20-token runs against PPSSPP (2,303 files): 1,363 regions,
   689 against PPSSPP's own code, all read. Facts and idioms (MIPS register
   names, loop headers, printf argument lists, API call sequences, the
   ATRAC3plus GUID, DEFLATE tables, SHA-1 rounds, FFmpeg's own API in
   psp2i_atrac's compat layer) and generic table shapes (a 227-token norm run
   in main.c's key-name table is the {key, "NAME"} shape; true run 5 tokens).
2. Function structure: gpu.c mul43 / to_clip and ge_vertex.c psp_ge_mul43 /
   mul33 had Math3D.h's Vec3ByMatrix43 / 44 expressions token for token ->
   rewritten as one column-walking loop (same order of additions); sascore.c
   simple_rate / exp_rate and the whole SetSimpleADSR conversion were
   PPSSPP's simpleRate / exponentRate / getXxxRate (via JPCSP, GPL-3) ->
   rewritten from pspautotests' hardware results (identical values for all
   131,072 inputs; checked); vfpu.c cross / quaternion products are the
   formulas (no shared structure).
3. Shader text: the GE texture functions (pspsdk pspgu.h) and idioms only.
4. Constants without a clean source: API values (GL, D3D, SDL, COM GUIDs),
   glTF, RFC 1951, Hinnant (cited), BT.601 (derived), the game's own import
   NIDs (0xA423A21B is in the EBOOT's import table), pspsdk struct offsets
   (recomputed: SceUtilitySavedataParam msData 0x5D4 ... sizeInfo 0x5FC).
5. Names: API names only (D3D11, DXGI, SSE, Win32, FFmpeg API).
6. Same-NID counterparts: wrappers (steps <= 0.57, no constants) and
   sceIoDevctl's memory-stick codes, now cited to pspsdk pspmscm.h /
   pspiofilemgr_devctl.h. adhoc.c hexval was PPSSPP's hex_to_digit range
   chain (the rule applied to chnnlsv.c on 11-03) -> digit-table lookup.
7. Provenance: transcripts since 11-03 open PPSSPP only on 11-07 (emu API
   docs, config and input files) for the separate PPSSPP mouse plugin; the
   recomp's mouse camera dates from 10-27. 28,255 pre-10-27 lines remain
   (the residual noted on 11-01); the scans above cover them as text.
8. Packages / binaries: no GPL or reference strings in FinalBuild's
   psp2i.exe / psp2i_atrac.dll or port/build; every dependency's licence is
   in licenses/. Still open: prod/ (pre-cleanup 7z / zip), FinalBuild
   modern_server.exe and psp2i-android.apk.

ctest 13/13 after the rewrites.

## Licence check 2026-11-18 (port/testwork/lic1118)

Scope as on 11-15 (main, psprecomp, psp2i_atrac; 156 C/C++ files), PSP plugins
excluded, Komak not compared (no PSN code). Compared with lic1115:
1. Copied text (20-token runs vs PPSSPP): 17 new regions, all 1-3 line idioms
   (assignment lists, GL delete/bind calls, for loops) in the new gl_ge.c
   interpolation code, the 11-15 rewrites, and sascore.c.
2. Function structure: no new resemblance; score changes come from the smaller
   reference set (idiom cut-off). Checked: adhoc_link.c drop_conn (the MAC
   address print format only), framerate.c guest_call (our runtime's own call).
3. Constants: gl_ge.c's match-key hash had Boost's hash_combine shape ->
   rewritten as the splitmix64 finaliser (Vigna, public domain / CC0), cited.
4. Same-NID counterparts: the netconf change scores 0.00; nothing new above 0.1.
5. Names and shaders: API names (D3D11 BlendOpAlpha) and idioms noted on 11-15.
6. Provenance: no PPSSPP / Komak source opened since the 11-15 check.
7. Packages: FinalBuild psp2i.exe / psp2i_atrac.dll: no reference strings;
   every shipped DLL's licence in licenses/. Still open: modern_server.exe,
   psp2i_trace.exe (11-02), prod/.

## Licence check 2026-12-03 (port/testwork/lic1203)

Scope: what the push publishes (main repo without port/plugins and the local
plugin folders, psprecomp, psp2i_atrac): 153 C/C++ files. Vendored WAMR
(port/third_party/wamr) checked by its licences instead of the text scans.
1. GPL notices: none in a published file; every hit is LGPL (psp2i_atrac and
   its FFmpeg interface copies) or a statement in the docs.
2. Copied text (20-token runs vs PPSSPP): 96 new regions, read. plugins.c's
   SHA-256 shares the FIPS 180-4 constants and state additions with PPSSPP's
   GPL-2 sha256.cpp, whose structure differs (unrolled macros vs one loop of
   the standard's formulas); api assignment lists match 75+ unrelated files;
   the rest are 20-49 token idioms in unrelated libraries.
3. Function structure: nothing new above 0.35 (libzip); sha_block 0.23.
4. Provenance: no PPSSPP / Komak source opened since 11-26. The GPL save plugin
   (kept local) shares no code with published files: its identifiers occur
   only as generic words or in the toolkit's own uOFW-based save code.
5. Packages: psp2i_atrac compiles 33 FFmpeg n5.1.4 files, all LGPL, no GPL
   configuration. WAMR: Apache-2.0 WITH LLVM-exception, WASI layer BSD-2
   (both shipped in licenses/); its FreeBSD math.c is not compiled.
   Binaries (port/build: psp2i.exe, psp2i_atrac.dll, item_trading.dll): no hits.
6. No PSN code (only the game's import NIDs, refused): Komak not compared.
