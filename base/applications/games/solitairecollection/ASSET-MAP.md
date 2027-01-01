# Replaceable artwork and audio
Assets resolve relative to SolitaireCollection.exe. Replace files with the application closed. No network, asset packaging service or recompile is needed. Names are the resource identifiers. PNGs use sRGB. Templates and the optional regeneration script are original to this collection.

| Relative to Assets/ | Format and dimensions | Use |
|---|---|---|
| faces/00.png … 51.png | RGBA PNG, 180 × 250 | Standard face. Index = 13 × suit + rank − 1. Suits are spades, hearts, clubs, diamonds. Aces rank 1. Keep the index at top left for overlapped cards. |
| large/00.png … 51.png | RGBA PNG, 180 × 250 | Large-print face selected in Preferences. Uses the same card indexing. |
| backs/jade.png, backs/indigo.png | RGBA PNG, 180 × 250 | Face-down cards in the corresponding theme. |
| backgrounds/jade.png, backgrounds/indigo.png | RGB PNG, 160 × 160 | Seamless repeating tabletop textures. |
| thumbnails/klondike.png, spider.png, freecell.png, pyramid.png, tripeaks.png | RGB PNG, 640 × 300 each | Game selection illustrations. Paths for all five live under thumbnails/. Keep essential artwork centered. |
| achievements/first_win.png, five_wins.png, daily_win.png | RGBA PNG, 96 × 96 each | First victory, fifth victory and first daily victory. Home displays earned and dimmed awards. |
| sounds/move.wav, sounds/win.wav | PCM WAV, mono, 22,050 Hz, 16-bit | Short move cue and victory cadence, legacy placeholders. |
| animations/movement.ini | ASCII INI | Section [motion], keys move_ms and transition_ms. Supported durations 40–1000 milliseconds. Preferences can disable interpolation. |

Assets/collection.ico contains 16–256 px native Windows application icons. Rebuild the executable after replacing the embedded icon (resource 101).

The shipping files are replaceable placeholders. tools/make_assets.py regenerates them with Python and Pillow. Rank lettering, suit outlines and textures are drawn directly by the generator. No font files or third-party game graphics are shipped.


## Drop-in packs, version 1

Create Assets/packs/<pack>/pack.ini with an ASCII [pack] section containing version=1 and name=Display name. Use letters, digits, hyphen and underscore in directory and file IDs (1–64 characters). Face packs require faces/00.png through faces/51.png in the suit order above. Supply any number of backs/<id>.png or tables/<id>.png. Faces, backs and tables are selected independently. Their profile identifiers are <pack>/faces and <pack>/<id> within each category. Reopen the app to discover new packs. Unknown saved IDs resolve to built-in art.

Recommended face dimensions are 180 × 250 or the imported 72 × 112. A decoded image is limited to 1024 pixels per axis and 400,000 pixels. Face banks have an eight-million-pixel aggregate limit. Tables tile at native scale. The 96 × 96 linen and slate surfaces are original. Use tools/make_extras.py to regenerate them and their accompanying sound placeholders. PNG previews in Table Studio read the selected files on demand. Gameplay uses detached bitmaps decoded by a background worker. Independent back/table changes reuse the worker's current face bank.

## Sound events

Install sounds/<identifier>.wav. Identifiers are pickup, placement, dealing, flipping, invalid, foundation, undo, hint, victory, achievement and interface. The undo cue covers redo. Use PCM16 WAV with one or two channels, 8–96 kHz and a maximum file size of 2 MiB. Short sounds work best. Gameplay and interface categories have independent switches. Master gain and mute apply to both. A 32-entry queue prevents input stalls. Under pressure events may be dropped. Repeated instances of an already playing cue are coalesced. Original placeholders ship for all eleven events.

## Supplied recording masters

The project owner authorized distribution with Orosi. Sounds/ contains takes for pickup, placement, flip, deal, invalid moves, foundation moves, undo and victory in PCM and MP3. The first WAV take of each group supplies pickup.wav, placement.wav, flipping.wav, dealing.wav, invalid.wav, foundation.wav, undo.wav and victory.wav. tools/import_sounds.py trims leading and trailing quiet samples, retaining 5 ms of attack margin and 25 ms of tail. Format remains 48 kHz stereo PCM16. The remaining events use synthesized placeholders. The original takes are preserved in the source handoff. See Assets/sounds/source-takes.json for hashes and exact frame ranges. Regenerate placeholders first, then run py tools/import_sounds.py Sounds Assets/sounds.

An optional faces/atlas.png contains 13 columns by 4 rows in ascending face-index order. tools/make_atlases.py builds all four sheets and checks every decoded tile byte against its source. Regenerate or remove this file after changing individual faces. Packs without a sheet use their numbered PNGs directly.

Gameplay keeps the original raster cards when the client area is at most 800 × 600 pixels. Larger windows use device-sized vector lettering, suits, pips and frames for the four shipped face atlases and vector artwork for Jade and Indigo backs. Imported portraits and patterned backs retain their original raster art with bicubic sampling. Table Studio previews use the original files.

The artwork worker identifies these six shipped PNGs by 32-bit FNV-1a over their file bytes. Replacing a sheet or back automatically selects the PNG rendering path. When intentionally regenerating the shipped art, verify its layout and update the matching fingerprints in app/packs.hpp to enable the vector renderer.

The five 640 × 300 library illustrations depict distinct miniature tableaux. Run py -B tools/make_table_previews.py to regenerate them independently from built-in Orosi faces and back artwork.
