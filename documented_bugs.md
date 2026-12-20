# Documented bugs

Known, currently-unfixed bugs. Parked items stay here until revisited —
do not silently re-attempt the same fixes without new evidence.

## 1. Track-details Artist/Album values vertically misaligned with their name labels

- **Status:** Open / parked. All attempted fixes reverted on 2026-12-19
  (branch `polishing`).
- **Area:** Now Playing / track-details page, TRACK INFORMATION section.
- **Severity:** Cosmetic, but persistent and user-visible on every toggle
  into the details view.

### Symptoms

In the track-details page, the **Artist** and **Album** values sit
vertically shifted (reported ~5 physical px upward) relative to their
left-hand name labels (`Artist`, `Album`). The plain (non-link) rows —
Title, Release Year, Genre, etc. — align correctly with their labels.

Artist/Album are the only rows whose values are clickable links
(`ButtonVariant::Ghost` buttons, `linkRow`); every other value is a plain
`Label` (`metaRow`). That difference is the strongest lead: whatever the
link rendering does differently introduces the offset.

Note the values legitimately use a larger font (`fontSizeBody`) than the
labels (`fontSizeCaption`), so glyph tops/bottoms will never coincide
exactly. The bug is a baseline shift beyond that inherent difference —
the values look like they belong to a different row.

A similar complaint was made earlier about the playback-bar artist/album
buttons.

### Reproduction

1. Start the app (fresh build — see "Stale-instance trap" below).
2. Open the track-details view **at runtime** by clicking the playback-bar
   artwork (or toggling Now Playing), i.e. after the app is already showing
   another page.
3. Compare the Artist/Album value baselines against their name labels and
   against the plain Title / Release Year rows.

The runtime-toggle path matters: agent-side screenshots taken a few
seconds after a **startup** launch of the details page measured aligned
(see Evidence), while user screenshots of the toggle-opened view show the
shift. Freshly-built pages may render differently on their first frame
before a later relayout corrects them — that timing difference was never
fully pinned down.

### Evidence gathered

- Screenshot pixel measurement (grim + PIL, display scale 2, crop around
  TRACK INFORMATION) of agent-launched builds at startup: with the
  hug-content 28px button build, Artist/Album glyph **tops were within
  1 physical px** of their labels and bottoms within ~1–2px — tied with
  the plain Title/Release Year rows. So at startup, seconds after launch,
  that build measured aligned.
- User screenshots of the runtime-toggled view consistently showed the
  shift on every build tried, including the one that measured aligned at
  startup (`f89a104`, double layout pass).
- These two facts conflict. Possible explanations, none proven:
  first-frame/stale-layout rendering that later relayouts heal (polls,
  resizes, hover, etc. trigger relayouts), and/or stale long-running
  instances rendering old binaries (see below).

### Attempted fixes (all reverted)

All in `src/ui/main_window.cpp` unless noted. Reverted by restoring the
file to its `e615233` state ("Align metadata values in a fixed column"),
plus removing uncommitted diagnostic scaffolding. Verified: file is now
byte-identical to `e615233`; no `MPDPLAYER_TEST_TOGGLE_NP` /
`m_testToggleNpAt` remnants in `src/`.

| Commit | Attempt | Outcome |
|---|---|---|
| `33f5b97` | Pin heights: `controlHeight` + `height` = 28px track-details links, 24px playback-bar artist/album buttons, on top of existing `minHeight` | User still saw the shift. |
| `372371c` | Replace `Button` links with `InputArea` + padded `Flex` + `Label` (hover fill via enter/leave) | Rows collapsed: `InputArea` measures at its assigned size (0 when unset) and only forwards layout, so the links measured zero height and stacked on top of each other. A later uncommitted variant with explicit height measured worse than plain labels. |
| `f34270e` | Hug-content `Ghost` buttons with default **center** content alignment (28px), name cells changed from `Box` to centered `Flex` rows; playback-bar buttons lose `contentAlign = Start` | Measured aligned in agent startup screenshots, but user still saw the shift in the toggled view. |
| `ca3ae9f` | "Restore hug-content buttons" — effectively a comment-only change on top of `f34270e` | No behavioral change; kept the stack honest about what was actually running. |
| `f89a104` | Run a **second full layout pass** at the end of `Application::buildScene` (`m_sceneRoot->layout(*m_renderer)`) | Based on the stale-assigned-height theory below. Startup screenshots measured aligned; user still saw the shift after toggling. Reverted. |

Also created and removed (never committed): temporary env-triggered
diagnostic (`MPDPLAYER_TEST_TOGGLE_NP`) that auto-toggled the Now Playing
view ~1.5s after startup to reproduce the runtime-toggle path for
screenshots. Removed together with the fixes; re-create it if needed for
the next investigation.

### Suspects / hypotheses (unproven)

1. **`Button::doLayout` label placement vs. assigned height**
   (`lib/ui/controls/button.cpp:838-924`). It snapshots
   `assignedHeight = height()` from the *previous* pass when
   `arrangingByLayout()` / size was assigned (lines 839-841), runs
   `Flex::doLayout`, then preserves the assigned box (858-860). For
   non-`Start` content alignment it vertically centers content with
   `targetTop = (height() - contentHeight) * 0.5F` (line 912) — using
   whatever `height()` is current at that moment. On a freshly built page
   that can be stale (0 or a previous layout's value), shifting text
   until a later relayout. This was the theory behind `f89a104`; the
   double layout pass did not convince the user, so treat as unproven.
   Note the current (reverted-to) `linkRow` uses
   `contentAlign = Start`, which skips the centering block entirely
   (line 872), relying on `Flex` + padding instead.
2. **Hover / Ghost / padding treatment — untested, user's suggestion.**
   The user explicitly suggested: *"try removing this hover effect to see
   if it would solve the problem."* This was **never tested**. In current
   code `Button` hover only changes colors (`applyVisualState`,
   `lib/ui/controls/button.cpp:751+`; Ghost hover = `ColorRole::Hover`
   fill), with no padding change found — but hover also goes through the
   internal `InputArea`, visual-state animation, and paint-dirty paths,
   and the buttons carry `paddingH = 6`. Worth an A/B: `setHoverSuppressed(true)`,
   a non-Ghost variant, and/or `paddingH = 0`, measured on the
   runtime-toggle path.
3. **Row alignment asymmetry.** `linkRow`'s row is `FlexAlign::Center`
   with a fixed-width `Box` name cell (190px, no layout participation
   beyond width), while `metaRow`'s row is `FlexAlign::Start`. The link
   button has `flexGrow = 1` and `minHeight = 28`. Any of these could
   interact with how the button's internal label is placed.
4. **Label vs. Button-label font metrics.** Button labels and plain
   labels may baseline differently at body size; the plain rows are the
   alignment reference and they are correct, so any fix must be checked
   against them, not just eyeballed.

### Relevant code

- `src/ui/main_window.cpp` — `metaRow` / `linkRow` lambdas in the
  NowPlaying case (~lines 1706-1747), TRACK INFORMATION assembly
  (~1765-1809); playback-bar artist/album buttons (~2199-2245).
- `lib/ui/controls/button.cpp` — `Button::doLayout` (838-924),
  `Button::doMeasure` (951-955), `applyVisualState` (751+),
  `resolveVisualStateColors` (714-749).
- `lib/render/scene/input_area.cpp` — `InputArea` measures at its assigned
  size (relevant to the collapsed-rows attempt).

### Next steps when revisiting

1. **Reproduce deterministically first.** Fresh binary, runtime toggle
   (click artwork), screenshot within ~1s of the toggle with the app
   window in front, then measure glyph tops/bottoms per row (plain rows
   as reference). Startup-page screenshots are not sufficient evidence —
   they measured aligned even for builds the user saw as broken.
2. **Test the hover hypothesis** (user's suggestion): suppress hover /
   change variant / drop `paddingH` on the link buttons only, re-measure
   on the toggle path.
3. If hover is innocent, instrument or unit-print laid-out label/button
   rects on a freshly built details page vs. after a relayout, to confirm
   or kill the stale-assigned-height theory in `Button::doLayout`.
4. Do not repeat the five attempts above without new evidence — in
   particular, do not rebuild the links on bare `InputArea` without an
   explicit measured height.

### Process traps found during this investigation

- **Stale-instance trap:** rebuilding does not affect an already-running
  `sirinia`. A long-running instance launched before several rebuilds
  kept rendering the old build and made correct fixes look broken.
  Always restart (`pkill -x sirinia` — never `pkill -f`, which can
  match your own shell) and confirm which binary is running before
  trusting any screenshot.
- **Screenshot loop:** the compositor (Noctalia's own) has no
  window-raise IPC, and no `wtype`/`ydotool`/`cage`/`weston` is
  available, so the user must click the app window to the front before
  `grim` captures it. `grim` + PIL crop/measurement worked well once the
  window was front (scale 2, 3200x2000).

## 2. Artist page is laggy for artists with many tracks

- **Status:** Open (reported 2026-12-20, `polishing`).
- **Area:** Artist detail page (`Page::ArtistDetail` in
  `src/ui/main_window.cpp`); example: **C418** — 54 tracks across
  2 albums in the reporter's library.
- **Severity:** Performance / responsiveness. Opening, scrolling and
  hovering the page feels laggy; small artists (a handful of tracks)
  are fine.

### Symptoms

With a many-track artist (C418: 54 tracks, 2 albums), the artist page
is noticeably laggy to interact with — scrolling and hovering stutter,
worse while artwork is still arriving. The same library in
virtualized pages (Tracks, Queue, Artists list) scrolls smoothly.

### Suspected causes (from code inspection, not yet profiled)

1. **No virtualization on this page.** The artist page switched from
   the virtualized `TrackListAdapter` list to manually built
   `TrackRow`s for *every* track inside a plain `ScrollView`
   (album-card restructure, `0d71530`). All rows are constructed,
   laid out and painted regardless of visibility; other pages pool
   ~a dozen row widgets via `VirtualListView`.
2. **Artwork-arrival full rebuilds.** Since artwork became per-track
   (`f74d0a8`), opening a many-track artist enqueues one artwork
   fetch per track; each arrival matches the ArtistDetail branch in
   the `WorkerUpdate::Kind::Artwork` handler and sets
   `m_rebuildRequested`, i.e. a full `buildScene` per arrived cover —
   dozens of full rebuilds (recreating all rows) in quick succession.
3. **Per-row artwork binding cost.** Every rebuild re-runs
   `artPathForTrack` (map lookup + possible `stat`) and
   `Image::setSourceFile` bind attempts for every row.

### Possible directions (not yet attempted)

- Return the grouped artist list to `VirtualListView` (the
  `ArtistGrouped` adapter mode still exists) while keeping the card
  visuals via row styling — trades the true container for pooled rows.
- Debounce/coalesce artwork-arrival rebuilds on this page (e.g. one
  rebuild per batch/interval instead of per cover), or refresh rows
  in place like the virtual list's `notifyItemChanged`.
- Profile first: measure frame time while scrolling a 50+-track
  artist with artwork already cached vs. cold, to separate cause 1
  from cause 2 before choosing a fix.

### Reproduction

1. Open an artist with many tracks (e.g. C418, 54 tracks).
2. Scroll the page and hover rows while covers load.
3. Compare with the Tracks page scrolled over the same tracks
   (virtualized — smooth).

## 3. Duplicate artist entries for collaborations ("Jay-Z & …")

- **Status:** Fixed on `polishing` (see below); reported 2026-12-20.
- **Area:** Artists tab indexing/search (`summarizeArtists`).

### Symptoms

Searching "jay-z" in the Artists tab returned the plain "Jay-Z" entry
plus two more collaboration-credit entries ("Jay-Z & …" / "Jay-Z feat.
…"). The previously installed build (album-artist-based indexing) had
a single Jay-Z entry; the duplicates were considered incorrect.

### Root cause

The track-credit artist indexing added for the "Crazy For You" case
(`b4a59c9`) summarized artists from raw track credits, so every
distinct collaboration credit string became its own list entry.

### Fix

- The Artists **list** is album-based again (one entry per album
  artist, as before), so collaboration strings don't create entries.
- Artist **collections** (detail page, play-all) still match track
  credits — now via `trackCreditsArtist()`, which splits collaboration
  separators (`&`, `feat.`, `featuring`, `,`) so collab tracks land on
  each credited primary artist's page (e.g. "Crazy For You" still
  appears under Lana Del Rey, and Jay-Z collaborations under Jay-Z).
- Trade-off: an artist who only ever appears as a track credit (never
  as an album artist) has no Artists-list entry of their own.
