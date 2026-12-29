# Motocross Direct3D library map

The game links the Xbox 360 Direct3D library statically (guest code
0x8296xxxx-0x829Axxxx). This file names the functions and device fields the
native renderer relies on. r3 is always the device unless noted.
"Confirmed" means read from the code; "likely" means inferred from use.

## Functions

| Address | Name | Notes |
|---------|------|-------|
| 8296FCE8 | SetViewport | confirmed (earlier work) |
| 8296FCD8 | SetScissorRect (likely) | stores device+12288 |
| 8297DCF0 | SetTexture | r4 stage, r5 texture; fetch constants at device+3230*4 |
| 82976BF8 | SetPixelShader | device+13068 |
| 82976E00 | SetVertexShader | device+13072, marks dirty bit 0x80000 |
| 82977018 | SetVertexDeclaration | device+12240, marks dirty bit 0x80000 |
| 82976850 | SetVertexShaderConstantF | r4 first register, r5 data, r6 count (vec4); stored at device+(r4+120)*16 |
| 82976928 | SetPixelShaderConstantF | same layout, device+(r4+376)*16 |
| 829701A8 | SetDepthStencilSurface | r4 surface, stored at device+12832; writes RB_DEPTH_INFO (device+10560) from surface+28 |
| 82970480 | SetRenderTarget | jumps to 8296FE18(device, r4 index, r5 surface): stored at device+12816+index*4. Surface 0 only adjusts mode bits, so the GPU keeps drawing into the previous target (the game's last post passes rely on this) |
| 82980958 | Clear | r6 flags (0x0F color, 0x10 depth, 0x20 stencil), r7 color, f1 depth, r9 stencil (the float takes r8's slot) |
| 82985228 | DrawPrimitiveUP | r4 type, r5 count, r6 data, r7 stride; begins via 82984D68 then copies |
| 829857B0 | DrawIndexedPrimitiveUP | r4 primitive, r5 min index, r6 vertex count, r7 index count, r8 indices, r9 index format, r10 vertices, stride at 84(r1). Scaleform shape path: 4/8/12-byte vertices (16_16 int position, color, edge/blend factors) |
| 82987C68 | Resolve (likely) | |
| 8296EE90 | SetSamplerState (float form, likely LOD bias) | |
| 8296D088-8296E908 | render state setters | one per state |
| 8296C660 / 8296C688 | device AddRef / Release | atomic counter at device+60 |
| 8296BC18 | resource Release | |
| 8297EE60 | Swap | only caller of VdSwap |

Draw packet builders (write PM4 DRAW_INDX): 8296B130, 8296B288, 8296CB50,
82971B68, 82972218, 82972638, 829764F0, 82978580, 8297F6E0, 829801A0,
82984D68, 82985270, 82985850, 82985C68, 829868B0, 82986B10, 8298EBF0,
8298EC90, 8298FD48, 82995ED8, 82A15B68.

## Device fields

| Offset | Meaning |
|--------|---------|
| +16 | dirty flags (u64) |
| +60 | reference count |
| +1920 | vertex shader constants (vec4 array) |
| +6016 | pixel shader constants (vec4 array) |
| +12240 | current vertex declaration |
| +12288 | scissor (likely) |
| +1152 | texture fetch constants, 24 bytes per stage (as the GPU sees them) |
| +12920 | bound texture object per stage |
| +12832 | bound render target surface (surface +24: width, +28: height, low 14 bits) |
| +13024 | viewport: float x, y, width, height (as the GPU gets it) |
| +13068 | current pixel shader |
| +13072 | current vertex shader |

## Scaleform (menus and HUD)

Scaleform's Xbox 360 renderer lives at 0x82463610-0x8246A278. BeginDisplay is
82468CA0. The renderer object keeps the device at +300, its pixel shaders at
+112 (number 1 first) and the current shader number at +56 (set by 82466458).

| Draws | Entry | Vertices |
|---|---|---|
| Text, images | DrawPrimitiveUP (82985228) | 28 bytes: float4 position, float2 uv, color |
| Shapes | DrawIndexedPrimitiveUP (829857B0) | 16-bit x, y; then a color; then edge factors (4, 8 or 12 bytes) |

Shapes get their position from vertex constants c0-c3, texture coordinates from
c4-c5 and a second texture's from c6-c7. Text and image
colors are ARGB (their vertex shader swaps red and blue); shape colors and edge
factors are ABGR (theirs don't).

Pixel shaders (mul = c2, add = c3, f = edge factors):

| Number | Result |
|---|---|
| 1 | solid color c0 |
| 2, 5 | texture * mul + add |
| 4 | text: vertex color * mul + add, alpha * texture alpha |
| 11, 12 | vertex color * mul + add; 11 also fades alpha by f.w |
| 13 | mix(vertex color, texture, f.z) * mul + add, alpha * f.w |
| 14 | mix(second texture, texture, f.z) * mul + add |
| 3, 6, 15-18 | the same for multiply blending: result fades to white by alpha |

Masks: 82467448 clears the stencil, turns color writes off and draws the mask's
shape; 82465E58 then draws only inside it; 82465EE0 ends it. The stencil
reference and masks are RB_STENCILREFMASK at device+10496. The game cuts some
icons with these on purpose (the star on a track's picture).

Device+12816 is the color target and +12832 the depth surface. Loading screens
draw without a depth surface, from the loading thread.

A movie (drawn by 824BDE98) is a tree of named clips. 824AD170 draws one clip
(r3) and, through 8247AD30, its children in order. Clip +148 is its handle:
+8 the name, +12 the full path, both string nodes that start with a pointer to
the characters. Its place in its parent is a 2D matrix with x at +76 and y at
+88, in twips (20 per pixel of the 1280x720 frame).

## Help & Options (OptionsState)

One screen for the main and the pause menu.

| Where | What |
|---|---|
| +60 | page: 0 list, 1 How to Play, 2 Controls, 3 Settings, 4 Credits, 5 ours |
| +92 | not 0 when opened from the pause menu (leaves out Credits) |
| +96 | the Flash menu; its +20 is the movie, +36 the selected row, +40 the row count |
| +100 | vector of entries, 32 bytes each: name (string, 28), function to call |

| Function | What |
|---|---|
| 82FBE7A8 | fills the list of entries |
| 82FBE060 | shows the page in +60 |
| 82FBE450, 460, 470, 350 | open Settings, Controls, How to Play, Credits |
| 82FBEA88 | buttons (r3 is the screen + 56); B on an unknown page returns to the list |
| 82FBD170 | builds the Settings page |
| 82FBC030 | changes a setting (r4: 1 right, 0 left) |
| 82FBCA30 | button prompts, by page |
| 8306F920 | translates a name; one it doesn't know comes back as it is |
| 830F1A58 | shows rows (r3 menu, r4 1, r5 vector of rows, r6 title) |
| 830EDD60 / 830EDA40 | sets the heading / selects a row |
| 826ACBD8 | gives the movie an array: MainMenuBoxes (texts), MainMenuSliderArray (0-10) |

The movie (r3 is menu +20, names are paths such as _root.NEWBLOCK._y):

| Function | What |
|---|---|
| 8233CF90 / 8233D038 / 8233D0E8 | sets a number (f1) / a text / a wide text |
| 8233D2B8 | reads a value: type at +4 (3 number, 4 text), value at +8 |
| 8233E470 | calls a function with an array of such values |
| 830ECED8 | UpdateMenuNew |

A row (36 bytes): wide string (28), enabled (byte), type at +32. The movie
(hud/scene_main_menu_hud.swf, Flash 8 script, BuildMenuNew) knows types 0 plain
entry, 1 slider of 10 chain links (SLIDER_C1-10), 5 name above a choice (boxfield),
and others for shops and events. Rows are _root.NEWBLOCK.ENTRYn. There is no
scrolling, so a page holds about 5 or 6 rows. UpdateMenuNew redraws sliders and
choices after their arrays changed, but not the names.

The game's own files are in assets/FileAccess.package (compressed). To read one, save
it from a hook on 82440990, which reads part of a file the game asked for by name
(82440CD8).

## Main menu (BikeClubState)

The same Flash menu and rows as Help & Options (src/main_menu.cpp).

| Where | What |
|---|---|
| +64 | vector of entries, 32 bytes each; +28 is the function, an object with the entry's untranslated name at +8 |
| +80 | the Flash menu |

| Function | What |
|---|---|
| 82FC65D8 | fills the list of entries |
| 82FC4FF8 | shows it, also when the player comes back from another screen |
| 82FC6B68 | buttons |
| 82FC4C10 / 82FC4D80 | another screen opens over it / it closes |

_root.THE_BG is the metal and chain frame behind the rows, sized by BuildTheBG.

## Capture plan

Capture at draw time, not per setter: hook the draw entry points and read the
complete state (shaders, declaration, textures, constants, render states)
from the device fields above. One hook per draw keeps the cost low and the
code small.

## 2D trace results (menus + in-game HUD)

- About 30 2D draws per frame (~900/s), all DrawPrimitiveUP triangle lists.
- One vertex layout: 28-byte vertices, float4 position, float2 texcoord,
  32-bit color (declaration 4076C5D0).
- One vertex shader (passes position via c0-c3, uv and color through) and
  two pixel shaders for everything Scaleform draws: text (84-byte microcode:
  vertex color * cxmul + cxadd, alpha * texture alpha) and images (60 bytes:
  texture * cxmul + cxadd). cxmul/cxadd are pixel constants c2/c3. The first
  trace mislabeled these; shader objects of type 7 are pixel shaders.
- Every draw has a texture: DXT1/DXT5 art, 8-bit and 32-bit textures, and
  1280x720 / 640x360 / 320x180 copies of the screen (blurred menu
  backgrounds), which need the 3D frame as a source.

## Render targets and threads (2026-12-22)

- 829701A8 SetRenderTarget(device r3, surface r4): one color target, stored at
  device+12832.
- 82970480 SetDepthStencilSurface (likely): r4 is sometimes 1, not a pointer.
- 82987C68 Resolve wraps 82986B10. Destination texture object in r6; its fetch
  constant (obj+0x1C) holds the physical base.
- The game issues Direct3D calls from two threads (world and HUD).
- Terrain colour textures: rendered as k_16_16_16_16, sampled as k_DXT1 from
  the same memory.

## Vertex streams (2026-12-22)

- SetStreamSource 8296F498(device r3, stream r4, buffer r5, offset r6, stride r7).
- Stream n uses vertex fetch constant 95 - n (fetch group 31 - n/3).
- The vfetch stride in shader microcode is not patched in memory; use the
  stride from SetStreamSource.

## Render state in the D3D device

| Offset | Meaning |
|---|---|
| +10548 | RB_DEPTHCONTROL as sent to the GPU (z enable bit 1 cleared when no depth surface) |
| +10572 | PA_CL_VTE_CNTL (setter 8296E2B8): 0x43F normally, 0x400 with the viewport off, for positions already in pixels (the movie player) |
| +12280 | Blend control, RB_BLENDCONTROL layout |
| +12284 | Top bit: blending on |
| +12292..12304 | Color write masks, render targets 0-3 (RGBA bits) |
| +12308 | Z enable as the game asked (setter 8296D7B0) |
| +12312 | Stencil enable as the game asked (setter 8296D858) |
| +12832 | Render target 0 surface, shared by both game threads |
| +13024 | Viewport: floats x, y, width, height, min z, max z. Scene draws use min z 1, max z 0 (reversed depth) |

## Surface objects

Render target and depth surfaces are views of EDRAM (render memory):

| Offset | Meaning |
|--------|---------|
| +24 | low 14 bits: width |
| +28 | RB_COLOR_INFO / RB_DEPTH_INFO: low 12 bits EDRAM base in 80x16 tiles, then format. Not a height |
| +44 | EDRAM bytes (4 per pixel, whole tiles): height = bytes / (width * 4) |

Objects at one EDRAM base share contents. The scene's color surfaces all
sit at base 0 and its depth at base 720; the 1280x720 SMAA passes test
against the scene depth through their own depth object (404295E0 vs the
scene's 404379E0), which only works because both are at base 720.

RB_STENCILREFMASK isn't kept in an obvious device field; the native
renderer reads it from the GPU registers at each draw (SDK draw observer).
