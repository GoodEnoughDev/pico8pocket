# Changelog

## Unreleased

- The sound synthesizer uses only integer math: the buzz waveforms, the
  noise filter and the dampen filters no longer use the FPU. Output stays
  within 57 dB of the previous float version on randomized SFX of every
  filter type. This is the reference model for a hardware synthesizer.
- String concatenation with numbers (`x..","..y`) and table constructors
  (`{x=x,y=y}`) allocate less. A busy wave of Bunny Survivor runs about 4%
  fewer CPU instructions per frame.
- `tools/rv32-profile/profile.sh` can run a QEMU plugin instead of logging
  every instruction (`P8P_QEMU=` a plugin-enabled `qemu-riscv32`): about
  20 seconds per run instead of 13 minutes. It models os20's 32 KiB
  instruction cache, `QUICK=1` prints a framebuffer hash, `OPHIST=1` counts
  opcodes, `PCOUNT=symbol` counts per source line and `AUDIO=1` includes
  audio rendering.

## 0.1.2 — 2026-12-01

- On runtimes with a writable scaler slot table (`pocket-runtime-ca45759`,
  shipped with this core), AUTO and 2X show the PICO-8 screen at exact 11x
  scale through a 128x128 scaler slot, instead of 2x into 320x288 (10x).
  1X keeps the small centred image. (#61)
- `pack()` exists, so carts such as Detris no longer stop at their first
  landing, and `tline()` is faster (Suika Demake). (#92)
- The `@`, `%` and `$` peek operators read the current screen, like
  `peek()`, `peek2()` and `peek4()`. They used to return the screen as it was
  at the last `peek()` call. Their reads past 0xffff wrap to 0x0000, so
  `%0xffff` reads 0xffff and 0x0000 as in PICO-8. (#77)
- With CART ICONS on, a cart started by a multicart `load()` prints the
  button icons of its own control mapping from its first frame. Text it
  printed in `_init()` used to show the previous cart's icons. (#83)
- A shorthand `if` whose statement holds a `[[ ]]` string that spans lines,
  such as `if(c)f[[a
  b]]else f[[c]]` in shrinko8 output, loads instead of stopping with
  "'end' expected near 'else'". (#78)
- `poke(0x5f34, ...)` works. With bit 0 set, a colour argument with
  `0x1000.0000` also sets the fill pattern from its fraction (`0x100`,
  `0x200` and `0x400` are the transparency, sprite and secondary-palette
  bits), so `circfill(x, y, r, 0x1008.5a5a)` draws a patterned circle. With
  bit 1 set, `rectfill`, `circfill`, `ovalfill` and `rrectfill` with
  `0x1800.0000` in the colour fill everything in the clip rectangle except
  the shape. Both match PICO-8 0.2.7. (#79)

## 0.1.1 — 2026-11-21

- The core ships the `pocket-runtime-19d9d50` openfpgaOS runtime. Its os20
  CPU runs at 100 MHz instead of 90 MHz, with faster division, single-cycle
  shifts and SDRAM open-row tracking, so carts run faster. Memories and
  sleep/wake work with it. Its final audio mix is louder (+12 dB) than
  v0.1.0's.

## 0.1.0 — 2026-11-04

- `rnd(table)` picks the same element as PICO-8 0.2.7, and `rnd({})` no
  longer advances the random state. The pick was different, so carts that
  place things with `rnd(table)` after `srand()` (such as `dino_sort`) built
  different levels. (#80)
- `reload()` into the cartdata range (0x5e00-0x5eff) now marks cartdata as
  changed, so it is saved like `poke()` and `memcpy()` writes. (#84)
- When all 192 per-cart control slots are in use, giving another cart its own
  mapping shows NO FREE CART SLOT instead of overwriting the first cart's
  mapping. (#85)
- The core ships the `pocket-runtime-902a8ad` openfpgaOS runtime, which
  writes cartdata and save states through to the SD card as soon as they are
  saved and reports save errors. The previous runtime only wrote them back when
  the core closed from the Pocket menu.
- Reverb and dampen echoes ring out after a sound ends. They used to cut off
  about 3 ms after the sound and resume, stale, the next time the channel
  played.

- Start and Select menus now behave alike. Both use the Pocket's convention:
  A or X chooses and B goes back one level, so B no longer selects in the Start
  menu. Both say CONTINUE and RESET CART, and resetting from Start now asks
  first. The cart's `menuitem()` rows and return row live in the Start menu,
  which Select reaches through a new CART MENU row, so they still work when
  Start is remapped.
- Button prompts use Analogue Pocket button glyphs (the same set as
  Butterscotch Pocket) on every menu page's new hint line, the Controls page,
  the reset and delete confirmations, the cart picker and the error screen.
- Carts' 🅾️ and ❎ glyphs in `print()` show the Pocket button each is mapped
  to. Display → CART ICONS turns this off. Settings move to version 2; version
  1 settings are kept.
- The Pocket's Button Mapping page names Start "Cart Menu", and A and B
  "Confirm" and "Back". It is now the place to remap buttons for every cart:
  the in-core Controls page only sets a cart's own mapping, and a custom
  global profile from earlier versions is reset to the defaults.

- `_set_fps(60)` in top-level code makes `flip()` loops there run at 60 fps,
  as in PICO-8 0.2.7, and `time()` stays continuous when the rate changes.
  Carts that run their title screen or whole game from top-level code used to
  run at half speed after calling it.

- `pal(c, v, 1)` keeps the low byte of `v` at `0x5f10 + c` and returns the
  byte it replaced, as PICO-8 0.2.7 does, instead of storing `v & 0x8f`. The
  display still uses the colour bits, so only peeks and return values change.

- The `btnp()` repeat delay and interval at `0x5f5c` and `0x5f5d` start at 0,
  which means PICO-8's defaults of 15 and 4 frames, instead of holding 15 and
  4. Repeat timing is unchanged; carts that peek these bytes now read 0 as in
  PICO-8 0.2.7.

- Add PICO-8's undocumented built-ins `_set_fps`, `_update_buttons`,
  `_get_menu_item_selected`, `_map_display`, `_mark_cpu`, `_startframe`,
  `__trace`, `holdframe`, `_update_framerate` and `set_draw_slice`. Carts that
  call them, such as ones that run their own main loop, used to stop at load.

- `stat()` returns 0 for codes the core does not model, as PICO-8 0.2.7 does,
  instead of `nil`; codes 64-71, 100 and 101 still return `nil`. It also
  reports PICO-8's values for `stat(5)` (43), `stat(11)`-`stat(15)`,
  `stat(104)`, `stat(109)`-`stat(111)` and `stat(124)`. Carts that compared
  `stat(108)` with `stat(109)` stopped with an arithmetic error.

- Add `reset()`, which returns the draw state at `0x5f00`-`0x5f7f` (palettes,
  clip, camera, pen colour, fill pattern, screen mode and memory mapping) to
  its boot values while keeping the cursor, as in PICO-8 0.2.7. Carts that
  called it stopped at load with "attempt to call global 'reset'".
- `line(x, y)` and `line(x, y, c)` continue from the previous line's endpoint,
  and `line()` starts a new polyline, as in PICO-8 0.2.7. They used to draw a
  single point, or read the colour as a coordinate. The pen is kept in
  draw-state RAM at `0x5f35` and `0x5f3c`-`0x5f3f`, so carts can peek and poke
  it.
- `map()` with its cell width or height left out draws the whole map, as in
  PICO-8 0.2.7, instead of only the first 16x16 cells. Carts that move the
  camera and call `map()` were missing everything past that corner, such as
  title logos and level scenery. The default follows a map moved or resized
  through `0x5f56` and `0x5f57`.
- `peek2(a, n)` and `peek4(a, n)` return `n` values, and `poke2` and `poke4`
  write every value they are given, as in PICO-8 0.2.7. They used to read and
  write a single value. `peek`, `peek2` and `peek4` also return no values for
  a count of 0, a negative count or `nil`, where they used to return one.
- `peek2`, `poke2`, `peek4`, `poke4`, `memset`, `memcpy` and `reload` reach
  upper memory (`0x8000`-`0xffff`) and wrap past `0xffff` to `0x0000`, as in
  PICO-8 0.2.7. Those addresses are negative numbers in PICO-8, and the
  functions used to ignore them: reads gave 0 and writes did nothing. Carts
  that keep extra sprite sheets, maps or level data in upper memory lost it.
  `serial(0x808, ...)` reads PCM samples from upper memory and wraps the same
  way.
- Music stops at a pattern whose four channels are all disabled, as in
  PICO-8, instead of playing through it.
- Music loops return to the loop-start pattern. They previously resumed one
  pattern after it, which could reach an empty pattern and play sfx 0 on all
  four channels.
- `sfx(nil)` plays sfx 0, as PICO-8 does. It previously acted as `sfx(-1)` and
  stopped every playing sound effect. `sfx()` with no arguments does nothing.
- Notes no longer click when they start, change volume, change waveform or
  end. As in PICO-8 0.2.7, each volume change ramps over about 2.9 ms, a sound
  that ends fades out on its last waveform, and a new waveform crossfades from
  the previous output. Low notes made the steps audible on the Pocket speaker.
- `sfx`/`music` voices match PICO-8's level and shape for each waveform. The
  triangle and tilted saw were half as loud as PICO-8 and the square, pulse
  and saw were too loud relative to them. `serial()` PCM plays at full scale,
  four times louder than before, as in PICO-8. The mix still saturates rather
  than wraps, so loud four-channel passages can clip.
- Add the secondary palette. `pal(c, v, 2)` and `pal(table, 2)` set its entries
  at `0x5f60`-`0x5f6f` instead of changing the draw palette, `pal(2)`, `pal()`
  and `pal(-1)` restore PICO-8's default pairs, and `fillp()` keeps its sprite
  (`0x0.4`) and secondary-palette (`0x0.2`) bits in `0x5f33`. With the sprite
  bit, `spr`, `sspr`, `map` and `tline` draw each pixel's secondary pair through
  the fill pattern; with the secondary-palette bit, shapes do the same. Output
  matches PICO-8 0.2.7 in 43 measured cases.

- `stat(80)`-`stat(85)` and `stat(90)`-`stat(95)` report 1970-01-01 00:00:00
  instead of nil or 0, so carts that read the date at load no longer stop with
  an arithmetic error. The Pocket runtime exposes no wall clock; a year before
  2000 tells a cart that the date is not real.
- Add `rrect` and `rrectfill`, which draw through the same clip, camera,
  palette and fill-pattern path as `rectfill`.
- `pal(p)` resets the draw or display palette, as the manual describes. It
  previously mapped colour `p` to itself, so temporary palette changes
  carried over into later drawing. `pal(0)` also resets transparency, as
  PICO-8 does.
- `spr()` honours fractional sizes, drawing `w*8` by `h*8` pixels. It previously
  truncated them to whole tiles, so a width below 1 drew nothing. As in PICO-8,
  a size left out or nil after `w` is passed counts as 0, not 1.
- The runtime error screen and the performance overlay draw text with the
  PICO-8 font instead of hand-drawn letters, so `M` and `N` are distinct and
  messages look as they do in PICO-8.
- X confirms in the Select system menu, as A does. Both are PICO-8's X button
  in play, but X used to toggle the profiler and close the menu, so choosing a
  row with it appeared to do nothing. The save-state screen keeps X for Save.
  Select+X still toggles the profiler, with the menu open or closed.
- `stat(57)` returns true while music plays, including during a fade-out, and
  false otherwise, as in PICO-8 0.2.7. It previously returned nil.
- Carts that set `_update60` inside `_init` now run at 60 fps, as in PICO-8
  0.2.7. The frame rate was chosen before `_init`, so those carts ran at 30 fps
  and called an `_update` that did not exist: the screen drew but the game never
  advanced. A 30 fps cart that replaces `_update` with `_update60` while running
  now gets two `_update60` calls per frame, as in PICO-8, instead of none.
- `print` and P8SCII now match PICO-8 0.2.7 in a pixel-exact comparison of 5,383
  cases, apart from the limits in `docs/compatibility.md`. `print` returns the
  lowest y as a second value, and `0x5f24` holds the print margin. Console
  scrolling, tabs, wrapping, blank lines, padded cells, backgrounds, invert,
  stripes, pinball mode, outlines, underlines, `\*`, `\v`, one-off characters,
  default attributes and custom fonts all follow the measured behaviour.
- `\^c` homes the cursor, `\0` omits the newline, `\f` keeps the pen and `\a12`
  plays an existing sfx. `cls()` resets the clip and ignores the draw palette,
  and `cursor()` with no arguments returns to 0,0. Frame delays and the `\a`
  note language remain unimplemented.
- Choosing another cart in Core Settings → Cartridge now switches to it while
  the core keeps running. The cart slot used to restart the core, and
  openfpgaOS stalled on "Loading app" after that restart. The app now checks
  the slot once a second and loads a new cart in place, with its own save
  states and cartdata.
- Start opens a PICO-8 pause menu with Continue, the cart's `menuitem` entries
  and Reset Cart. It uses the cart's mapped buttons, honours `0x5f30`
  suppression, and also opens from `extcmd("pause")`. Select still opens the
  system menu. As in PICO-8, `btn(6)` is true for one frame per press and
  `btnp(6)` does not repeat.
- Menu text uses the PICO-8 font data instead of a separate hand-drawn font, in
  which letters such as `M` and `N` were hard to tell apart.
- `circfill` draws the same shape as PICO-8 0.2.7: each row is filled out to
  the outline `circ` draws. Rows near the top and bottom of a circle were
  previously too narrow, so small filled circles looked pinched.
- Support every `0x5f2c` screen mode: 64x128, 128x64 and 64x64 stretches,
  mirroring, flips and quarter-turn rotations. Pause menus and save-state
  previews show the transformed image.

## 0.0.35 — 2026-10-21

- Library filename cleanup scans `Assets/pico8/common/` recursively and keeps
  carts in their existing folders. Title searches recover failed BBS aliases,
  but only exact cart-byte matches can supply a new identity. A unique verified
  identity is used automatically after checking all candidates; ambiguous and
  unmatched files offer search, manual-ID, skip and stop choices.
- Saved byte-bound metadata supports offline conflict resolution even when the
  PNG cache is missing. Empty BBS searches are treated as no-match results;
  interrupted requests offer Retry without a misleading more-results option.
- Add a PICO-8 diamond icon to the Offline Collections plugin.
- Add guarded VM delegate lookups, optimize dense iterator execution, and
  update the production hot-code layout while retaining fallback paths.
- Resolve inherited reads that end in nil inside the guarded delegate, avoiding
  an unnecessary Lua fallback while respecting later table/metatable changes.
- Replace the audio synthesizer's per-channel divide by 56 with an exact
  reciprocal calculation, preserving integer results and PCM output.
- Preserve the published v0.0.34 install URL, no-cartridge-adapter declaration,
  and L/R/System Menu control labels in the packaged core.

- Browse paginated Recent and Popular public BBS releases in the Pocket Sync
  plugin. View a cart's BBS page or download its original PNG to the Pocket.
  Listing and cart requests share pacing; cached installs work offline and
  individual downloads preserve managed dependency bundles.

- Replace the Cart Thumbnails plugin with Offline Collections under the same
  repository URL. Release CI uses pinned Go/TinyGo builds, cartridge-free actual
  WASI tests, complete core provenance and a new exact plugin asset inventory.
  Retire thumbnail CLIs and reuse the existing Go/TinyGo tooling; preserve SD artwork.

- Add a Pocket Sync / pupdate plugin for Pico Arcade's 35 BBS games and Trail
  of the Sorcerer's companion, with verified cache reuse, paced downloads and
  atomic offline-bundle updates. No game assets or PICO-8 binaries are bundled.
- Add offline BBS cart handoffs, parameters and session return history, with a
  Select-menu return row and refreshed per-cart save/control identities. The
  optional bundle occupies tail slot 20; existing save slots stay in place.
  Runtime state version 2 preserves parameters and still reads version 1.
  Launcher compatibility restrictions clear when their collection is installed.
- Legacy compressed carts ending in a source terminator, including Space
  Picanoid, compile without changing decoded cart bytes or save identities.
- Known incompatible cartridge revisions are blocked before execution with an
  explanation and Select-menu recovery. The compiled list and README table
  share one registry, initially covering Pico Arcade, Trail of the Sorcerer
  and Pico Backrooms. Matching uses decoded content rather than filenames.

## 0.0.34 — 2026-10-19

- Lua-to-Lua calls set up and tear down their frames inside the
  interpreter loop instead of through `luaD_precall`/`luaD_poscall`, and C
  functions reached by a tail call (`return peek(...)`) or used as a `for ...
  in` iterator (`pairs`, `ipairs`) take the same fast path as ordinary API
  calls. A Lua call costs about 15% less on the Pocket's CPU; whole frames
  run 1-3% faster (Celeste 2, Kiloman, Moss Moss, Grippy). Frames are
  identical on all 68 local carts; hooks, errors and coroutines behave as
  before.
- `circfill()` and solid `rectfill()` clip each shape once and fill rows
  four pixels at a time, instead of a clipped span call per row. Rows above
  or below the clip rectangle are skipped. Output is identical (frame
  hashes on 114 carts plus a fuzzed camera/clip/fillp/pal cart); Celeste 2's
  tower room saves about 2-3% of a frame.
- `exit()` is a no-op instead of an undefined global. It is not PICO-8 API,
  but Yarn calls it while drawing its score panel once all levels are
  unlocked, which stopped the cart with "attempt to call global 'exit'". Carts
  that define their own `exit` (Snail) keep theirs; save states are unaffected.
- Muting audio in the system menu skips synthesizing it: music, notes,
  effects envelopes, fades and `serial()` PCM keep advancing exactly as they
  would audibly (`stat()` and music timing are unchanged, verified against
  normal rendering on 69 carts), but no samples are generated. Muting now
  frees the audio share of every frame (A in the profiler, 3-5 ms in Celeste
  2); before, it rendered everything and then multiplied it by zero.
- The PICO-8 platform shows a PICO-8 banner in the Pocket's platform list
  (`Platforms/_images/pico8.bin`, generated from
  `assets/branding/pico8-platform.png` by `scripts/platform-image.py`).
- The core is now `zenibako.pico8` on the `pico8` platform: its files live
  in `Cores/zenibako.pico8`, `Assets/pico8/...` and `Platforms/pico8.json`
  instead of `Askent.pico8pocket`/`pico8pocket`. To upgrade, move your
  carts from `Assets/pico8pocket/common/cards/` to
  `Assets/pico8/common/cards/` and delete `Cores/Askent.pico8pocket`,
  `Assets/pico8pocket` and `Platforms/pico8pocket.json`. Save states,
  settings and cartdata kept by the Pocket under `Saves/pico8pocket` move
  to `Saves/pico8` the same way.
- Cartridge pause-menu entries from `menuitem()` are listed in the Select
  system menu, right after RESUME (24 of 65 carts in one tested library add
  them). A selects an entry and closes the menu unless the callback returns
  true; left/right are passed to the callback, the index's button filter
  (`menuitem(1|0x300, ...)`) is honoured, and button glyphs in labels are
  shown as letters. The main menu scrolls when the list is longer than the
  screen. Menu entries are not part of save states: loading one keeps the
  entries the cart has set up since it started. Existing save states still
  load.
- Audio voices are synthesized at 24 kHz (PICO-8 itself runs at 22050 Hz)
  and interpolated to the 48 kHz output, roughly halving audio CPU: Kiloman's
  music drops from about 890 to 470 host instructions per output sample,
  Tetyis by a third. Loudness envelopes and pitch match the previous output
  (checked on seven carts); save states keep their 48 kHz units, so files
  move freely between this and earlier builds.
- Frame skipping no longer gets stuck off. The update-only cost it relies on
  was only measured on skipped frames, so one slow update (Kiloman loads the
  next room inside `_update` when you drop into it) could switch skipping
  off for the rest of the room at about 12 FPS. While a cart is over budget
  without skipping, one draw in 15 is now skipped to re-measure.
- `menuitem(i, label)` without a callback relabels an entry and keeps its
  callback, as in PICO-8. Moss Moss's colorblind toggle could be switched
  on but not off.
- `split()` of a non-string (`nil`, `false`) returns nothing instead of
  raising an error, as in PICO-8. Turning Moss Moss's colorblind mode back
  off stopped the cart with "bad argument #1 to 'split'".
- `==` and `~=` compare numbers, nil, booleans and strings inside the
  interpreter loop instead of calling out; only tables and userdata, which
  may have `__eq`, still take the call (2-3% of Moss Moss's frame).
- Save states with a large Lua heap save again. The store reserved the
  compressor's worst case for the raw size, so any state over ~256 KB raw
  was refused even though it compresses far smaller: Moss Moss's ~500 KB
  state takes 84 KB.
- Global names read inside `local _ENV=obj` code that miss the object and
  resolve through its `__index` table are found without leaving the
  interpreter loop. Moss Moss, which runs its objects this way, needs 4.4%
  fewer host instructions per frame; field reads and `__index` functions
  (Celeste 2) are unaffected. `luaV_equalobj_` moved out of BRAM to make
  room, as `==` no longer needs it for common types.
- A global name that resolves to nil no longer interns the
  `"__PICO8_SANDBOX"` string for the env-fallback lookup; the sandbox is
  read from the registry's globals slot. Celeste 2 does about 360 such
  lookups per frame and needs 4.4% fewer host instructions per frame; the
  smaller interpreter loop frees about 760 bytes of BRAM.
- PICO-8 API calls cost less: arguments are read straight from the Lua
  stack instead of through `lua_gettop`/`lua_type`/`lua_tonumberx`, and the
  interpreter calls light C functions through a short dedicated path when no
  call or return hooks are set. Celeste 2 makes about 1,900 such calls per
  frame; together with the sandbox change it needs 9.4% fewer host
  instructions per frame than before, Moss Moss 2.7% fewer.
- The frame-skip budget at 30 fps is 32 ms instead of 30 ms (a frame lasts
  33.3 ms). Celeste 2's tower rooms and grapple rope, whose frames fit,
  were dropping to every other frame drawn; on the Pocket they now stay at
  30 visible FPS.
- The diagnostics overlay shows F, the full runtime step the frame-skip
  scheduler times (update and draw plus audio serviced mid-frame, GC and
  frame setup). R1 is kept while F + A + P fits the budget; U and D alone
  can add up to less.
- `time()`/`t()` compute frames ÷ FPS with integer arithmetic instead of a
  double-precision divide and conversion, which the Pocket emulates in
  software (identical results, checked over 236 million frame counts).
  Celeste 2 calls `time()` for every pixel of its grapple rope: drawing an
  80-pixel rope costs about 30% fewer instructions.
- Table reads and writes with a constant name (`spr`, `level.width`,
  `self.x`, `o.x = ...`) remember, per instruction, where in the table they
  last found the key, and check that one slot before doing a full hash
  lookup. Objects built the same way share the hint. In Celeste 2's tower
  room the RV32 build runs 4.8% fewer instructions per frame (measured on
  an RV32 build under QEMU). A hint is the node's byte offset, kept in an
  array parallel to the bytecode (four bytes per Lua instruction), so a hit
  needs no index arithmetic: another 2.8% in that room, together with
  `<`/`<=` comparing numbers inside the interpreter loop instead of calling
  out.
- The interpreter keeps the Lua program counter in a register and writes
  it back only before calls, errors, metamethods and the collector, checks
  hooks only at servicepoints, and no longer range-checks every opcode. On
  the Pocket the per-instruction dispatch drops from 17 to 11 RV32
  instructions with no branches, and the interpreter loop takes 600 fewer
  bytes of BRAM. Error messages report the same lines as before.
- `load()` and `loadfile()` accept Lua source only, not precompiled
  bytecode, which Lua 5.2 runs without verifying (PICO-8 has neither
  function).
- Fill-pattern shapes (`fillp` with `rectfill`, `circfill` and friends) are
  drawn four pixels at a time instead of clipping and pattern-testing each
  pixel separately, and `rectfill` works out its pattern rows once per
  rectangle. Celeste 2's tower room, whose background columns and fog are
  pattern fills, needs 29% fewer host instructions per drawn frame. 27 of
  the 65 tested carts use `fillp`; their frames are unchanged, as are those
  of a randomized pattern/camera/clip/palette test cart.
- The interpreter checks its service hook (audio and input pumping during
  long frames) only at jumps, loop back-edges and calls instead of before
  every instruction, with the hook period cut from 8192 to 2048 so service
  happens as often as before. Celeste 2 needs 12.7% fewer host instructions
  per frame than when the Celeste check was added. Carts that
  split a long `_init` across frames may now reach their first frame a
  frame or so earlier or later.
- The `all()` iterator reads the table directly and computes `#t` only at
  empty slots instead of on every step. Moss Moss, which iterates with
  `all()` throughout, needs about 26% fewer host instructions per frame.
- Numbers are converted to text (`tostr`, `print(n)`, `..`) with integer
  arithmetic instead of a double-precision `sprintf`, which the Pocket's
  single-precision CPU emulated in software: about 4200 RV32 instructions
  per number down to about 40. The text is identical (checked for all 2^32
  values against glibc and against the SDK's musl).

## 0.0.33 — 2026-10-06

Local hardware-test build.

### Highlights

- Moves the SDK and Pocket runtime (`os20` bitstream, `os.bin`) to the
  openfpgaOS API 0.9.0 generation shipped with Diablo 1.1.0. The application
  only uses the video, audio and input APIs, which are unchanged; the new
  bitstream and kernel still need a physical Pocket regression pass.
- Fetches Diablo as a pinned shallow, sparse Git checkout instead of a
  GitHub-generated tarball, so builds no longer depend on tarball checksums
  staying stable. The three runtime files remain SHA-256 pinned.
- Backports two newer z8lua fixes: `chr()` accepts up to 32767 values like
  PICO-8 v0.2.5+, and the obsolete `atan2(x, 0x8000)` bug emulation is gone.
- `peek(addr, n)` now allows up to 32767 values and reserves Lua stack space
  first. Previously any `n` above ~20 wrote past the C function's stack slots
  and could corrupt the heap.
- The 2× presentation pass resolves the palette and pixel doubling through a
  per-frame lookup table and writes two doubled source pixels per 32-bit store,
  halving framebuffer stores and removing the per-pixel palette branch.
- Host runtime tests build with GCC as well as Clang.
- Unflipped `spr()` calls share `map()`'s unpacked 8×8 tile blitter instead
  of the general per-pixel sprite path, and fully visible `print()` glyphs
  write their pixels directly. String arguments to `print()` skip the
  `tostring` conversion. Rendered frames are byte-identical.
- Lua's many small allocations are served from size-class free lists instead
  of musl's `malloc`.
- The Lua `debug` library is no longer visible to cartridges. PICO-8 has no
  such global, and Tetyis printed its table address on screen because of it.
  Existing save states remain compatible.
- Clip bounds poked into draw-state RAM are clamped to the screen, so they
  can no longer make renderers write past the framebuffer.

- The z8lua interpreter reads and writes existing entries of plain tables
  (string or integer keys) directly in its dispatch loop instead of calling
  `luaV_gettable`/`luaV_settable`. Globals, fields, array elements and method
  lookups all take this path; metatables, missing keys, string indexing and
  the `_ENV` sandbox fallback keep the original code.
- The Lua garbage collector waits until the heap reaches 4× the live data
  (Lua's default is 2×) before starting a cycle.
- `blit_tile` replaces `draw_sprite` in the 14 KiB on-chip BRAM so the larger
  interpreter loop still fits.
- `make deps` records the applied z8lua patch set and reapplies all patches
  from a clean tree when it changes, instead of checking each patch alone.

- `.p8` text carts now load like PICO-8 itself: UTF-8 glyphs in the Lua
  source (control codes, button symbols, characters 128-255) are converted
  back to single P8SCII bytes. Kiloman previously crashed decoding its data
  strings because they kept their multi-byte UTF-8 form.
- `print()` is a port of Fake-08's PICO-8 text engine: the complete
  256-glyph default font (including the smaller uppercase letters and
  button/kana glyphs), custom fonts at `0x5600`, and P8SCII control codes
  such as `\f` colour, `\#` background, cursor moves, wide/tall/inverted
  modes, one-off glyphs and `\^!`/`\^@` memory pokes. `print(str, col)`
  sets the colour and `print()` returns the right-most x position.
- Drawing can be redirected with `0x5f55` (to the sprite sheet or upper
  memory) and back, which carts such as Kiloman use to compose sprites.
- `palt(bitfield)` sets transparency for all sixteen colours at once.

- Writes into screen memory (`poke`, `memset`, `memcpy`, `reload`, print
  pokes) update only the affected framebuffer pixels instead of packing and
  unpacking the whole screen. Kiloman `memset`s its health bars about 26
  times per frame, which previously cost over half a million pixel
  conversions per frame.
- Full-screen packing and unpacking use aligned word loads and stores.
- `split()` and other number conversions parse plain decimal integers up to
  32767 directly instead of through `strtod` (exactly equivalent; checked
  against `strtod` for every integer string from -99999 to 99999).

- `spr()` with a negative sprite number draws nothing. Kiloman uses `-1`
  as "no sprite", which previously painted a black box under the player
  while shooting.
- The audio queue adapts to the frame time: it keeps about 1.5x the time
  between top-ups queued (43-170 ms), so slow frames no longer drain the
  buffer and make music stutter, while fast carts keep the low latency.

- Input follows PICO-8's once-per-frame sampling. The mid-frame updates that
  keep busy-wait loops responsive may now only add buttons for `btn()`: a
  quick tap released during a long frame is no longer dropped before the cart
  reads it, and a press arriving after the cart's `btnp()` check fires on the
  next frame instead of never.
- `btnp()` honours the repeat delay and interval at `0x5f5c`/`0x5f5d`,
  including 255 to disable repeating, as Kiloman does.
- Custom SFX instruments: notes with the custom bit play SFX 0-7 as an
  instrument at its own speed, loops and effects, transposed relative to C-2
  and scaled by the note volume, restarting as PICO-8 does. 31 of 65 carts in
  one tested library use custom instruments or filters.
- SFX filters: detune (second oscillator), buzz and noiz waveform variants,
  reverb (two feedback delays) and dampen (high-shelf filters), plus the
  hardware reverb/low-pass bits at `0x5f41`/`0x5f43`. Behaviour follows
  zepto8/Fake-08. Carts that use neither feature render bit-identical audio
  (checked on 34 carts); audio CPU in Kiloman roughly doubles on the host.
- Saved states keep the 0.0.32 audio layout; instrument voices and filter
  memory are not saved and restart on the next note.
- `serial(0x808, ...)` plays raw 8-bit PCM at 5512 Hz and `stat(108)` reports
  the queued samples; Impossible Mission RT previously hung waiting on it.
- `_update` and `_draw` run as a coroutine, so `flip()` inside them ends the
  frame as in PICO-8 (Kiloman's pauses, Explorers' menus) instead of
  returning immediately.
- The fill-pattern glyph constants (`▒`, `█`, `…`) are defined, so
  `fillp(▒)` no longer clears the pattern.
- A colour passed to `pset`, `line`, `rect(fill)`, `circ(fill)` or
  `oval(fill)` also becomes the pen colour, as in PICO-8.
- `pal()` also resets transparency, as in PICO-8. Tetyis's falling piece
  kept the ghost piece's transparent colour and was drawn as an outline.
- `stat(26)`/`stat(56)` report the ticks played in the current music
  pattern. The piconiccc demo synchronises its scenes to them and stopped
  with an error.
- `trace()` returns its message and `cstore()` is accepted as a no-op, like
  Fake-08. Pirates Trial crashed in `trace`. Both are numbered after the
  existing built-ins, so earlier save states still load.
- `local x += 1` and the other compound operators are accepted after
  `local`, as in PICO-8 (`local x = x + 1` using the enclosing `x`). Space
  Station Demo and The Lost Night failed to load; Fake-08 rejects them too.
- An inverted clip rectangle no longer produces negative-length spans; Snail
  crashed on it.

Profiling Tetyis on the host showed its own `_draw` repeats the HUD, falling
piece and ghost piece ten times per frame (a misplaced `end`). Together, these
changes cut host instructions per gameplay frame by 26% with byte-identical
output.

### Measured on Pocket hardware

Profiler readings from test builds during development (U/D in ms):

| Cart | Before | After |
| --- | --- | --- |
| Tetyis (gameplay) | L20 V5, U24 D73 | L32 V8, U15 D58 |
| Kiloman (stage) | crashed on load | L40 V10, U4 D48 |

Moss Moss runs from its `.p8.png`; the multi-platform export ZIP that
contains it cannot be loaded directly.

### Known limitations

- PICO-8's distort and half-rate hardware audio bits (`0x5f42`, `0x5f40`)
  and the click-removing crossfade between notes are not implemented.
- The PICO-8 pause menu and `menuitem()` entries are not available.
- Save-state persistence, `cartdata`, cartridge selection and menu input need
  a physical Pocket regression pass on the new API 0.9.0 runtime.

## 0.0.32 — 2026-08-22

Local hardware-test build.

### Highlights

- Moves the Pocket hardware/runtime base from the July openfpgaOS API 0.7.0
  snapshot to the matched API 0.8.1 SDK and runtime shipped by the official
  Diablo port. The application, OS image and `os20` bitstream now come from a
  mutually compatible generation rather than mixing old SDK headers with new
  binaries.
- Uses the newer dual-issue VexiiRiscv `rv32imafc` configuration at a
  timing-closed 90 MHz, with 32 KiB instruction and 64 KiB data caches and the
  August openfpgaOS Pocket fixes.
- Pins and verifies the Diablo source archive and all three Pocket runtime
  files by checksum so local builds cannot silently drift with upstream.

### Expected impact

- This is primarily a hardware/runtime-base test. It may improve consistency,
  cache behaviour and input/runtime correctness, but does not remove z8lua's
  interpreter cost by itself; CPU-heavy cartridges still need real-device
  profiling before performance claims are made.
- Save-state persistence, cartridge selection, menu input and audio must be
  regression-tested on physical Pocket hardware because the kernel/SDK base
  changed together.

## 0.0.31 — 2026-07-25

Second public alpha release.

### Highlights

- Reworks adaptive rendering around separately measured update and draw costs.
  Overloaded 30/60 FPS carts now skip drawing only when it materially protects
  game speed, recover visual cadence faster after heavy effects, and retain a
  bounded amount of frame-time debt instead of introducing extra waits.
- Expands the opt-in Select+X profiler with labelled logical/visible FPS,
  update/draw/audio/presentation timings, render divisor, approximate Lua work
  and PICO-8 API call categories. This makes CPU, drawing and presentation
  bottlenecks distinguishable on real Pocket hardware.
- Adds faster ordinary `map()` tile rendering, cheaper `mget()`/`fget()` and
  Lua table iteration, no-op palette/transparency fast paths, and a unity-gain
  audio path. Effect- and tile-heavy cartridges spend less time in common hot
  loops, although CPU-bound carts can still miss their target frame rate.
- Removes the experimental `FULL SOFT` scaler after hardware testing showed a
  visibly blurry result. Crisp pixel-perfect `2X` remains the default and the
  only enlarged display mode in this release.
- Confirms on physical Pocket hardware that all ten save-state slots persist
  after leaving and reopening the core, cartridge selection works on every
  fresh launch, Select is the sole menu shortcut, and the profiler starts off.
- Keeps the public package cartridge-free. No PICO-8 games, ROMs or third-party
  sound banks are included.

### Known limitations

- This is still an alpha and does not provide complete PICO-8 compatibility.
- Multicart `load()` switching, ZIP extraction, native 11× display output and
  the PICO-8 pause menu are not implemented.
- CPU-heavy cartridges such as BAS Escape, UFO and later Celeste 2 scenes can
  still run substantially below their intended frame rate.

## 0.0.27 — 2026-07-23

First public alpha release.

### Highlights

- Runs single-cartridge `.p8` and `.p8.png` PICO-8 games on Analogue Pocket.
- Adds a Select-driven system menu with per-cartridge controls, ten compressed
  save-state slots with previews, restart and cartridge switching.
- Implements PICO-8 graphics, input, fixed-point Lua execution, four-channel
  audio, `cartdata`, `dget` and `dset` compatibility.
- Provides pixel-perfect `2X` and optional full-screen soft scaling.
- Adds an opt-in FPS/runtime/audio/presentation profiler with Select+X.
- Fixes persistent-state slot alignment for the `os20` Pocket runtime.
- Includes compatibility and performance work for minified carts, heavy
  effects, large off-screen fills and responsive input under load.

### Known limitations

- This is an alpha and does not provide complete PICO-8 compatibility.
- Multicart `load()` switching, ZIP extraction and the PICO-8 pause menu are
  not implemented.
- CPU-heavy cartridges may run below their intended frame rate.
- Save persistence changes require confirmation on physical Pocket hardware.
- No cartridges, ROMs or third-party sound banks are included. Users must
  provide cartridges they are legally entitled to use.
