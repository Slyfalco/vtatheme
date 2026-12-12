/*
 * The Paf C++ functions page.cpp calls (the SDK has no stubs for Paf's C++ API).
 * Each entry: flags, library NID, function NID (from ScePaf-RE, as engram-vita uses them; or
 * computed: first 4 bytes LE of SHA-1(mangled name + "PAF"), each checked against ScePaf's export
 * table, since a missing import would stop the module loading).
 * Flags 8 = weak import: Paf isn't loaded yet when *main plugins start.
 */

	.arch armv7a

	.macro paf_stub symbol, library_nid, function_nid
	.align 4
	.global \symbol
	.type \symbol, %function
\symbol:
	.word 0x00000008
	.word \library_nid
	.word \function_nid
	.align 4
	.endm

	.section .vitalink.fstubs.ScePafCommon,"ax",%progbits
	paf_stub _ZN3paf6common18MainThreadCallList8RegisterEPFvPvES2_, 0x3C1965CD, 0x6735B503
	paf_stub _ZN3paf6common18MainThreadCallList10UnregisterEPFvPvES2_, 0x3C1965CD, 0x4A8115D5

	.section .vitalink.fstubs.ScePafToplevel,"ax",%progbits
	paf_stub _ZN3paf6Plugin4FindEPKc, 0x4D9A9DD0, 0x004D98CC
	paf_stub _ZN3paf6Plugin12CreateWidgetEPNS_2ui6WidgetEPKcRKNS_7IDParamES8_, 0x4D9A9DD0, 0x923F763A

	.section .vitalink.fstubs.ScePafWidget,"ax",%progbits
	paf_stub _ZNK3paf2ui6Widget8GetChildEi, 0x073F8C68, 0xB8CA08DA
	paf_stub _ZN3paf2ui6Widget8SetColorERKNS_4math2v4EPNS_5TimerEiifPFvS7_PNS0_12AnimListenerEPvSA_SA_ESA_, 0x073F8C68, 0x627CDA4E
	paf_stub _ZN3paf2ui6Widget7SetSizeERKNS_4math2v4EPNS_5TimerEiifPFvS7_PNS0_12AnimListenerEPvSA_SA_ESA_, 0x073F8C68, 0x046AA07D
	paf_stub _ZN3paf2ui6Widget8SetScaleERKNS_4math2v4EPNS_5TimerEiifPFvS7_PNS0_12AnimListenerEPvSA_SA_ESA_, 0x073F8C68, 0xEE467CF8
	paf_stub _ZN3paf2ui8ListView16SetSegmentHeaderEiPNS0_6WidgetEbb, 0x073F8C68, 0xF37CEE15
	paf_stub _ZN3paf2ui8ListView13GetSegmentNumEv, 0x073F8C68, 0x399CBF5A

	paf_stub _ZN3paf2ui5Plane10SetTextureERKNS_13intrusive_ptrINS_5graph7SurfaceEEEij, 0x073F8C68, 0x440A9334
	paf_stub _ZN3paf2ui6Widget14SetBehind_coreEPS1_, 0x073F8C68, 0xD6FB21CB
	@ Unnamed ScePafWidget export (SceShell calls it with 1 on the home wallpaper): (Widget*, 1)
	@ moves the widget's drawing into its scene's background pass, before the icon bubbles.
	paf_stub vta_paf_widget_bg_pass, 0x073F8C68, 0xCB95F8F2
	paf_stub _ZN3paf2ui6Widget6SetPosERKNS_4math2v4EPNS_5TimerEiifPFvS7_PNS0_12AnimListenerEPvSA_SA_ESA_, 0x073F8C68, 0xE29AB31F
	paf_stub _ZN3paf2ui6Widget6SetRotERKNS_4math2v4EiPNS_5TimerEiifPFvS7_PNS0_12AnimListenerEPvSA_SA_ESA_, 0x073F8C68, 0xF50BF15B
	paf_stub _ZN3paf2ui6Widget8FindAnimEi, 0x073F8C68, 0x31025E5E
	paf_stub _ZN3paf2ui6Widget12SetMetaAlphaEfPNS_5TimerEiifPFvS3_PNS0_12AnimListenerEPvS6_S6_ES6_, 0x073F8C68, 0x543F0959

	.section .vitalink.fstubs.ScePafGraphics,"ax",%progbits
	paf_stub _ZN3paf5graph7SurfaceC1EPNS0_11SurfacePoolEii9ImageMode10ImageOrderiib, 0xA070D6A7, 0x7C8B2A63
	@ What the wave's draw does before drawing the wave: the frame's clear (wave off keeps it).
	@ arl::Gl(), unnamed (ArlInstance*, 2) state set-up, Disable, DepthMask, ClearColor, Clear.
	paf_stub vta_arl_gl, 0xA070D6A7, 0x6C448991
	paf_stub vta_arl_state2, 0xA070D6A7, 0x199BD5F2
	paf_stub vta_arl_disable, 0xA070D6A7, 0x5F8FDEC7
	paf_stub vta_arl_depth_mask, 0xA070D6A7, 0x2AE23377
	paf_stub vta_arl_clear_color, 0xA070D6A7, 0x7D9BA8E7
	paf_stub vta_arl_clear, 0xA070D6A7, 0xE4C9C2EA
	paf_stub _ZN3paf5graph7Surface4CopyEiPKv10ImageOrderii, 0xA070D6A7, 0xE57728C4
	paf_stub _ZN3paf5graph7Surface6AddRefEv, 0xA070D6A7, 0x29FC820B
	paf_stub _ZN3paf5graph7Surface7ReleaseEv, 0xA070D6A7, 0x9FAF51CF
	paf_stub _ZN3paf5graph11SurfacePool7GetPoolEi, 0xA070D6A7, 0x0AED177D
	@ the plugin's own picture memory (big pictures): a SurfacePool on a block we map ourselves
	paf_stub _ZN3paf5graph11SurfacePoolC1EPviPKcPKNS_6memory13HeapAllocator6OptionENS1_10MemoryTypeE, 0xA070D6A7, 0xEEC40427
	paf_stub _ZN3paf5graph11SurfacePoolD1Ev, 0xA070D6A7, 0x2FBA10B9
	@ video pictures: 8-bit pictures with a palette object each
	paf_stub _ZN3paf5graph11SurfaceCLUTC1EPNS0_11SurfacePoolE9ImageModei, 0xA070D6A7, 0xD9637C55
	paf_stub _ZN3paf5graph7Surface10AttachCLUTERKNS_13intrusive_ptrINS0_11SurfaceCLUTEEE, 0xA070D6A7, 0xA5E7D5C0
	paf_stub _ZN3paf5graph7Surface4LockEi, 0xA070D6A7, 0xFE59371C
	paf_stub _ZN3paf5graph7Surface6UnlockEv, 0xA070D6A7, 0x400B595D
	paf_stub _ZN3paf5graph7Surface11DecodeImageEPNS0_11SurfacePoolEPNS1_10LoadOptionERNS_13intrusive_ptrIS1_EEPvj, 0xA070D6A7, 0xC84832A2

	.section .vitalink.fstubs.ScePafStdc,"ax",%progbits
	paf_stub _Znwj, 0xA7D28DAE, 0xFC5CD359
	paf_stub _ZdlPv, 0xA7D28DAE, 0x1B77082E
	paf_stub sce_paf_memset, 0xA7D28DAE, 0xE148AF94

	.section .vitalink.fstubs.ScePafResource,"ax",%progbits
	paf_stub _ZN3paf7IDParam9ID2IDHashERKNS_12basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEE, 0x2836DC9B, 0x5F05DE68

	.section .note.GNU-stack,"",%progbits

	@ The registry (the SDK has no user-side stub): sceRegMgrGetKeyStr(category, name, buf, size).
	@ iconload.c reads /CONFIG/THEME current_theme, which the shell sets on a theme switch.
	.section .vitalink.fstubs.SceRegMgr,"ax",%progbits
	paf_stub vta_reg_get_str, 0xC436F916, 0xE188382F
