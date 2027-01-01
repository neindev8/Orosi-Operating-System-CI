# Asset provenance

The read-only inventory was LiberNT-v3-assets-2026-11-18. The recursive scan counted 48,536 files. Assets/packs/provenance.json records counts by top-level directory, every imported source path, original bitmap resource ID, and SHA-256 hashes of the input and installed PNG. Re-run tools/import_cards.py with the inventory root to verify the delivery ZIP and all 272 entries from propuestas_orosi/manifest_complete.json before conversion. Python/Pillow is needed only for regenerating artwork.

| Source or family | Decision | Basis |
|---|---|---|
| 10_graficos_pendientes/cards, default/clasica_renovada | 52 faces and 12 backs | INTEGRACION_CARDS.md authorizes Orosi integration and identifies newly generated illustrations and constructed glyphs. |
| Same location, default/orosi_geometrica | 52 faces and 12 backs | Same project instructions and manifest. Input hashes must differ from the inherited originals. |
| Bavarian families, original masks, Joker and signs | Excluded | Regional symbols and additional resources are outside these five French-suit games. The four inherited FreeCard masks carry separate attribution obligations. |
| Taskbar, rebar, tray, status backgrounds, win8.msstyles previews | Excluded | Windows chrome assets with no verified grant for shipping as tabletop artwork. |
| Studio, large print, jade, indigo, linen, slate, home illustrations and awards | Shipped | Original project generators under tools/. No external font files are bundled. |
| Eleven sound cues | Shipped | Original synthesized PCM placeholders. Replace independently. |

The artist's Orosi integration instructions establish project-specific intended use. No general third-party sublicense was found. Preserve this file and the provenance JSON in the distribution. Re-evaluate rights before extracting assets for an unrelated product.


## Supplied recording masters

The project owner authorized distribution with Orosi. Sounds/ contains takes for pickup, placement, flip, deal, invalid moves, foundation moves, undo and victory in PCM and MP3. The first WAV take of each group supplies pickup.wav, placement.wav, flipping.wav, dealing.wav, invalid.wav, foundation.wav, undo.wav and victory.wav. tools/import_sounds.py trims leading and trailing quiet samples, retaining 5 ms of attack margin and 25 ms of tail. Format remains 48 kHz stereo PCM16. The remaining events use synthesized placeholders. The original takes are preserved in the source handoff. See Assets/sounds/source-takes.json for hashes and exact frame ranges. Regenerate placeholders first, then run py tools/import_sounds.py Sounds Assets/sounds.
