# Omok UI guide

Use this guide for the Web UI. The owner chose Toss blue `#3182F6`, 20 px card radii and embedded Pretendard. Apple HIG (layout, color, dark mode and concentric shapes), Toss TDS (typography, color and writing), Radix Themes (spacing and radius scales) and Material 3 (surface roles) inform these choices; values below are app tokens, not claimed copies of those systems.

A first-time player should notice the board or the main action first, find familiar controls in the same places, and know what happens from the Korean button label alone.

## Geometry and type

- **Spacing:** 4, 8, 12, 16, 24, 32, 48 px. Default card padding 24, card gap 16, row gap 12, label-to-control 8, icon-to-text 4. Short-view and dense review cards may use 16 px padding and 12 px gaps. Do not invent intermediate spacing steps to fit a screen.
- **Radii:** 8 px chips and small segments; 12 px controls and ordinary list rows; 20 px cards, panels, dialogs and board frame; full round for stones, avatars and toggles. For closely nested outlines sharing a corner center, use `inner = max(0, outer - inset)`. This does not couple an independent 12 px button to its containing 20 px card.
- **Typeface:** [Pretendard v1.3.9](https://github.com/orioncactus/pretendard/tree/v1.3.9) Regular 400 and SemiBold 600 only, tabular figures for numeric columns. Bundle the unmodified upstream WOFF2s and OFL copyright/license; application About must make the notice available. Fallback: Malgun Gothic, then system sans-serif. Do not request a synthetic 700.

| Token | `rem` | 보통 (16 px root) | 크게 (18 px root) | Unitless line height |
| --- | ---: | ---: | ---: | ---: |
| `type.caption` | .75 | 12 px | 13.5 px | 1.45 |
| `type.label` | .875 | 14 px | 15.75 px | 1.55 copy, 1.35 controls |
| `type.body` | 1 | 16 px | 18 px | 1.55 copy, 1.35 headings |
| `type.section` | 1.125 | 18 px | 20.25 px | 1.35 |
| `type.title` | 1.5 | 24 px | 27 px | 1.35 |

The `글자 크기 · 크게` setting changes only the root from 16 to 18 px. Keep the type scale relative to it, use `word-break: keep-all` for Korean copy with wrapping for long unbroken strings, and let text blocks grow. Control and row heights are minimums for scaled or wrapped labels. Never reduce font size to solve overflow.

## Surfaces and color

Dark is the default. Set semantic variables per theme. No raw color values in components. Define depth relative to the parent: `canvas` is the application background; `base` is a card or bar on canvas; `raised` is an interactive area on base (lighter in dark, darker in light); `sunken` is an inset on base. All three adjacent surface steps are below 1.2:1 in both themes. Use the 1 px `border.subtle` to separate non-interactive cards/rows from their parent, and `border.strong` for any control boundary or persistent selection that must be visible to identify it. `border.subtle` is decorative and cannot serve as the only state indicator. Reserve one soft shadow for dialogs/popovers, not default cards; avoid shadows as the only separator.

| Role | Dark | Light |
| --- | --- | --- |
| `surface.canvas` | `#0F1115` | `#F2F4F6` |
| `surface.base` | `#171A21` | `#FFFFFF` |
| `surface.raised` | `#1F232C` | `#E9EDF2` |
| `surface.sunken` | `#12151B` | `#F6F8FA` |
| `text.primary` | `#F2F4F6` | `#191F28` |
| `text.secondary` | `#B0B8C1` | `#495362` |
| `text.muted` | `#6B7684` | `#6B7684` |
| `border.subtle` | `#303641` | `#CBD2DC` |
| `border.strong` | `#707C8C` | `#697585` |
| `focus` | `#83B5FF` | `#1B60C8` |
| `danger` | `#F66C78` | `#B12036` |
| `review.best` ★ | `#58CC91` | `#187044` |
| `review.good` ● | `#80BCFF` | `#175EA8` |
| `review.inaccuracy` ▲ | `#F2C46D` | `#805300` |
| `review.mistake` ◆ | `#F6A270` | `#973D13` |
| `review.blunder` ✕ | `#FF8188` | `#B12036` |

Use `text.secondary` for all required captions, coordinate labels outside the board, graph axes, metadata, inactive controls and status detail. `text.muted` is not a text color for required content, even in a theme or context where it happens to pass. Move classifications are review-only: use both a distinct shape and an accessible name, not color alone. Keep the primary accent for actions, not text links. Destructive actions use `danger` text on raised; destructive confirmation identifies the action with its specific button label and may use a filled treatment only if its foreground passes contrast. Use the secondary text color for tertiary buttons and links.

### Contrast ledger

WCAG relative luminance in sRGB, rounded to two decimals, ratios shown as `n:1`. Column order within each theme is **canvas / base / raised / sunken**. The full role matrix includes pairings not used by a particular screen, so new placements can be audited without guessing. Required normal text needs 4.5:1. Essential control lines and focus indicators need 3:1 against their adjacent UI surfaces.

| Foreground | Dark | Light |
| --- | --- | --- |
| `text.primary` | 17.14 / 15.79 / 14.27 / 16.58 | 15.02 / 16.56 / 14.09 / 15.56 |
| `text.secondary` | 9.42 / 8.68 / 7.84 / 9.12 | 7.06 / 7.79 / 6.62 / 7.31 |
| `text.muted` (not required text) | 4.09 / 3.77 / 3.41 / 3.96 | 4.19 / 4.62 / 3.93 / 4.34 |
| `danger` | 6.60 / 6.08 / 5.49 / 6.38 | 6.09 / 6.71 / 5.71 / 6.30 |
| `review.best` | 9.41 / 8.67 / 7.84 / 9.11 | 5.54 / 6.10 / 5.19 / 5.73 |
| `review.good` | 9.50 / 8.75 / 7.91 / 9.19 | 5.95 / 6.56 / 5.58 / 6.16 |
| `review.inaccuracy` | 11.60 / 10.69 / 9.66 / 11.22 | 6.04 / 6.66 / 5.66 / 6.25 |
| `review.mistake` | 9.29 / 8.56 / 7.73 / 8.98 | 6.36 / 7.02 / 5.97 / 6.59 |
| `review.blunder` | 7.87 / 7.25 / 6.55 / 7.61 | 6.09 / 6.71 / 5.71 / 6.30 |
| `border.subtle` (decorative) | 1.56 / 1.43 / 1.30 / 1.51 | 1.38 / 1.52 / 1.30 / 1.43 |
| `border.strong` | 4.45 / 4.10 / 3.71 / 4.31 | 4.25 / 4.68 / 3.98 / 4.40 |
| `focus` | 9.02 / 8.31 / 7.50 / 8.72 | 5.36 / 5.91 / 5.03 / 5.55 |

| Fixed pairing in both themes | Ratio |
| --- | ---: |
| White `#FFFFFF` on accent `#3182F6` | 3.71:1 |
| White `#FFFFFF` on pressed accent `#1B64DA` | 5.41:1 |
| Board coordinates `#4C341D` on wood `#E3B36A` | 6.01:1 |
| White stone numbers `#F7F7F5` on black stones `#111111` | 17.60:1 |
| Black stone numbers `#111111` on white stones `#F7F7F5` | 17.60:1 |
| Grid `#5F4529` on wood `#E3B36A` | 4.61:1 |
| Forbidden cross/win line `#9F1D26` on wood `#E3B36A` | 4.08:1 |
| Win line `#9F1D26` on white halo `#F7F7F5` | 7.31:1 |

**Recorded owner deviation:** keep white text on `#3182F6` primary buttons in both themes for the Toss look. Its 3.71:1 contrast does not meet WCAG AA for normal text; apply this exception only to that pairing. Do not substitute it for body, link or status text, or describe the screen as fully AA-compliant.

## Components and layout

- **Navigation:** 56 px top bar; `홈 · 대국 · 내 기보 · 실험실` in both themes. Lab is always visible; the developer toggle only gates advanced controls. Use a neutral filled and outlined active item; don't spend the primary blue on navigation. Outline icons are 20 px at 1.75 stroke in 36 px targets.
- **Buttons:** 44 px regular; 36 px compact for toolbars, table actions and secondary dialog controls. Use at most one blue button per screen region; the default placement is bottom right, or full width at the bottom of a card/dialog. Use neutral raised secondary and text-only tertiary treatments. Use a 2 px focus ring with a 2 px offset. Buttons with visible labels need no duplicate tooltip.
- **Cards and tables:** section titles use `type.section`/600; support copy uses `type.label` or `type.caption` on `text.secondary`. Chips are at least 24 px high. Rows are at least 44 px normally or 36 px in compact tables. Use dividers and keep headers and filters outside the scrolling rows or sticky. When switching scenes, reveal the selected move, rest the list on whole rows, and give the selected cell a persistent marker with at least 3:1 contrast against the cell.
- **Board:** keep warm wood, A–O columns and 1–15 rows, corners at 20 px. Coordinates use `type.caption` with the dedicated board ink; do not scale them down with the drawing. Preserve the board size between play, review and result at the same viewport where columns fit. Show a hover ghost only on a legal, empty point during a live human turn. Show a red ✕ at forbidden points only when Black is to move; do not show a ghost on them or show forbidden marks on final boards. Use a separate last-move ring with a dark under-stroke, not the hover or forbidden style. Draw the end-of-game winning line between its endpoint stones, with a contrasting halo and no crossing move numbers. No hint button and no first-run coach marks. The review coach card is retained.
- **Page layout:** use max 1200 px content and 24 px side gutters. Validate at 1366×697 and 1093×550 CSS px. At these widths play has one 360 px information column, with a player/turn card, recent moves, and secondary actions. Review trades that fixed width for the available space: title/actions and a low graph above side-by-side move list and coach card. On narrower widths the move list and coach stack. Prioritize the board, current move and conclusion; secondary data may scroll within its card.
- **Overflow:** at both reference viewport sizes, keep the board, turn/result, review graph and principal actions visible without page scrolling. Long tables and coach details scroll inside their panels. Settings and dialogs use a viewport-bounded outer shell and an internally scrollable body, with action buttons reachable and preferably pinned. Never clip content or shrink text to fit. For viewports below the desktop layout range, stack columns and permit page scrolling instead of clipping.
- **Dialogs:** up to 420 px wide, one soft shadow, 20 px corners. Use an opaque surface for reliable text contrast. Anchor the non-modal end overlay near the edge with fewer stones, leave the winning line visible, and reserve at least 24 px from each board edge for coordinates at the reference viewports. `보드 보기` dismisses it. In modal settings/confirmations, use focus containment and return focus to the invoking control. Focus cancel by default in destructive confirmations.
- **Motion:** 160 ms ease-out for hover/press/fade, 220 ms for dialogs, 120 ms stone drop. Disable all transitions and animations when reduced motion is enabled.

## Korean writing and audit

Use 해요체 for sentences; labels are short actions, for example `대국 시작`, `바로 두기`, `복기하기`, `다시 두기`. Use one grammatical pattern for sibling actions and reserve engine jargon for Lab. Before approval, check spacing and radii, type roles/weights and line heights, color and text contrast, button/target heights, icon style, one accent action per region, copy, selection visibility, and internal scrolling. Compare both viewport sizes in dark; repeat in light with `크게` and record CSS viewport and DPR.
