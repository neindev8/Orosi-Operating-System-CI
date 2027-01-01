# Handover

Implemented a standalone Windows collection with five playable engines, a GDI+ front end and replaceable original artwork. The independent engine target contains the rules, portable deal shuffle, legal-move enumeration, serializer and bounded finish planner. The presentation owns input, interpolation, resource loading and atomic profile updates. Classic Orosi Solitaire and Spider remain in the source inventory.

## Validation

The release qualification runs in two processes per architecture. The rules suite checks 180 seeded deals across fifteen game/difficulty combinations, serialization after legal moves, blocked pyramid cards, pairs and kings, TriPeaks adjacency, FreeCell transfer capacity, Spider suited runs, Klondike reveals and verified finishing plans in all five games.

The desktop suite opens the real executable under a unique temporary profile. It enters all five games, uses hints and fullscreen, starts a daily deal, drags a winning card, terminates the application without a shutdown notification and relaunches it. It then checks recovered state, persisted undo, automatic finish, keyboard activation and duplicate win-credit prevention. It attempts Windows touch injection only when the point belongs to the test window. The logs distinguish an executed touch test from an unavailable injection session.

The two evidence screenshots show the actual home screen and Klondike window on Windows 11. The build logs, rule and desktop results, tested OS build and portable binary checksums accompany the handover. Physical touchscreen testing and multi-monitor DPI transitions remain device qualification items. Finish uses a bounded search; daily and random deals may be unsolvable.

## Deliverables

bin/amd64 and bin/x86 contain portable applications and their resources. The qualification subdirectories contain matching native test tools. The package includes CMake targets, C++ sources, tests, all 120 asset files, the optional artwork generator and the release packaging script. See INTEGRATION.md for integration and ASSET-MAP.md for replacement contracts.


## Rendering performance

FreeCell previously rebuilt the tabletop, reshaped text and resized every PNG on each pointer frame. The renderer now retains the stationary scene in a device-independent bitmap, rasterizes each visible card once per size and appearance, and reuses fonts. Exposed regions copy from that bitmap. Active cards composite separately, and ordinary pointer movement invalidates the union of the old and new card bounds. Resizing or changing the board invalidates the scene. Drag eligibility checks the selected run directly. Hints, fullscreen and finish requests no longer write an unchanged profile.

On this Windows 11 host, the same daily FreeCell deal at 1078 × 744 was timed before and after. Each phase uses five warmups and 30 synchronous redraws. The drag phase moves a real card, then drops it into a free cell and asserts the persisted move count. AMD64 median drag redraw fell from 1486.10 ms to 1.92 ms; the new 95th percentile was 3.31 ms. New x86 median was 2.26 ms. Alternating selection and deselection fell from 1941.87 ms to 3.86 ms median on AMD64. These timings describe this local workload and exclude display scanout. The exact sample summaries are in evidence/amd64-before.txt, evidence/amd64-after.txt and evidence/x86-after.txt.

The mean absolute per-channel difference between the old and new home images was below 0.5 on a 0–255 scale after caching the scaled table texture. On the same daily deal, canceling a drag restored the exact pre-drag board in each build. The new renderer snaps scaled card art and the repeating table texture to device pixels. See evidence/render-comparison.txt.


## Experience, customization and sound

Inventoried 48,536 files, checked 272 source hashes and integrated 128 cleared card images. Table Studio exposes four face decks, 26 backs and four independent tabletops. Four optional PNG sheets are verified tile-by-tile against the source faces. The worker decodes the requested generation and reuses the current face bank on independent back or table changes. Warm selection uses bounded rectangle damage and a direct GDI outline. Mouse capture remains active across each press/release, including a canceled drag.

Added numbered deals, restart, durable redo, ranked hints, safe promotions, streaks, fewest-move records and optional victory effects. Existing daily seeds and game rules remain compatible. New rule tests exercise hint legality and sequential safe promotions across 180 deals. Profile tests cover migration, branch invalidation and redo after reloading. Desktop tests exercise the five game entries, undo, completion, drag and crash recovery on real Windows.

Integrated original pickup, placement, flip, deal, invalid-move, foundation-move, undo and victory recordings supplied in Sounds/, with redistribution authorized for Orosi. Three synthesized cues (hint, achievement and interface) complete the eleven-event set. The installed PCM samples match their source frame ranges. The audio worker owns decoding, XAudio2 and voice lifetime. Per-group enablement, master gain and mute persist between sessions.

The benchmark verifies actual native selectors, cancellation, seed zero, four legal drops and five statistics rows. It waits for each published deck generation before measuring the next switch. See evidence/*-experience.txt, evidence/*-selection-current.txt and evidence/sound-assets.txt for raw measurements. The standalone daily benchmark matches the earlier selection procedure. The extended benchmark also measures fresh-process startup, deal activation, release to first board paint, animation and audio dispatch, durable save and process memory. Results use a warm Windows filesystem cache and include desktop scheduling.

## Desktop comparison and table interaction

Played the installed Microsoft Solitaire & Casual Games as a guest after Xbox returned 1170000. In Klondike, dealing a five of clubs and clicking it moved it onto a red six. Hint demonstrated a run traveling onto its destination. The timer switch immediately changed the board header. In TriPeaks, playing a five and then a four raised the score and uncovered a card. The home screen, per-game statistics and custom deck picker each retained the game's visual context. Switched from Classic to the Challenges faces, then restored Classic and the timer. The guest app retained an automatically created unnamed theme.

On Orosi's saved Klondike board, Hint outlined every card in the destination column. Moving the indicated run raised the score from 85 to 90, but the footer went blank. Undo restored 85 points and 63 moves. The library gave no sign of those 63 moves, the linen tile showed seams, and its light texture made the dark-mode home heading hard to read. Records displayed zero moves as a personal best for games never won. These observations drove the changes below.

The library now shows resume/completion state for the matching level and dated challenge. Dark library chrome stays legible with a light table. H cycles ranked suggestions, marking the exact source and receiving position with numbered endpoints. Double-click or M chooses a safe foundation or a unique occupied tableau destination in Klondike, Spider and FreeCell. Ambiguous moves remain manual. Card reveals, cleared cards and promotions provide score feedback. A completed deal offers a next action and retains undo. The new Table guide opens to the current variant, illustrates rules with the selected faces, and supports all five games and keyboard navigation. Scores and fewest moves remain unrecorded until a win. Tile edge sampling was corrected without changing the scene cache or drag surfaces.

Remaining depth differences include historical records by difficulty, best times and a full multi-move tutorial. In Microsoft Spider, the tutorial highlighted the two of spades, accepted a single click onto the three, exposed the queen and guided the next move. Orosi now includes a short practice decision in each guide. Both answers go through the real rules on a disposable board. The numbered hint route is stationary, including with reduced motion.

The library illustrations now show five distinct card layouts using original Orosi artwork. Solitaire gameplay loads the same thumbnail files and keeps them cached. The guide, game switching, audio and reversible quick placements were exercised in the native desktop suites. See evidence/*-experience.txt and evidence/*-selection-current.txt for measurements. Comparison screenshots of the updated Orosi library, hint and guide are in evidence/*-refined.png.

Added fifteen difficulty records and fastest winning times. The records dialog filters all five rows by difficulty. Legacy profiles keep their existing aggregate statistics, sessions and undo history. They contribute no reconstructed historical times. New qualification fixtures cover faster and slower wins, paused intervals, daily deduplication, undo/redo, migration and recovery.

Added 20 linked practice moves across five local boards. Klondike teaches uncovering and foundations, Spider completes a 13-card suited run, FreeCell temporarily parks a blocker, Pyramid exposes a king and pairs with the waste, and TriPeaks chains ranks and wraps king to ace. The desktop qualification exercises incorrect inputs, replay, completion, partial exit, final pile contents and saved-profile isolation.

Added five strategy boards with sixteen guided moves and per-move explanations. Klondike, Spider and FreeCell include moving intact sequences through the existing rules engine. Desktop qualification covers reasons, final piles, replay, mistakes, early exits and byte-identical saved profiles.
