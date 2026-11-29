# Pixel UI and CJK reading fonts

The optional `x4c-serial` build uses square theme controls. Icons and display
refresh policy are unchanged. Stock builds retain their original corner radii.
The UI Font and Book Font settings remain independent. Settings > Reader includes
a direct Book Font entry; the full Text Settings screen also keeps its Font tab.
The menu selector lists installed UI-capable SD fonts; the book selector lists
installed reader fonts. Neither selector offers CrossPoint-Default. If no
compatible SD font is available, the firmware's built-in fonts remain in use.

Use Ark Pixel 12px Proportional (the supplied `zh_tw` face) for menus and Source
Han Sans HW for book text. The font installer keeps the UI language preference;
select a language in Settings as before. Simplified Chinese translations are
included only in serial-reader builds. Other existing languages remain available.
Ark Pixel covers Chinese and many Latin/Cyrillic characters. Scripts absent from
it use the firmware's existing built-in fallback, so those scripts may have a
different appearance.
The supplied Ark files lack nine characters used by the Chinese translation.
Setup rasterizes just these missing characters from Source Han into the UI
assets; they use Source Han's shape. `--ui-fallback-font` can select another
supplementary face. Setup checks that every Chinese menu character is covered.
The supplement is restricted to Chinese characters and punctuation. Missing
characters in other scripts continue through the original built-in UI fallback.

With the reader/simulator stopped, run from the checkout:

```sh
.venv/bin/python scripts/setup_reader_fonts.py \
  --ui-font /path/to/ark-pixel-12px-proportional-zh_tw.ttf \
  --ui-license /path/to/OFL.txt \
  --reader-font /path/to/source_han_sans_hw_vf.ttf
./scripts/run_simulator.py
```

The script needs the existing font-conversion Python dependencies, including
fontTools and freetype-py. It generates the UI's three existing size slots (8, 10
and 12 pt) from a monochrome **12px native grid**, then repeats pixels with no
interpolation. The nearest positive integer scale gives 12px for the small slot
and 24px for both larger slots. Advances, bearings and kerning use the same grid.
The larger slots therefore share a physical size, and the small text is smaller
than the previous 150 DPI rasterization. Font scaling is baked into SD assets;
the reader needs no runtime scaling buffer. Body text is unchanged.

The assets contain the supplied font's Basic Multilingual Plane glyphs, plus missing
Chinese menu characters from the supplementary face. Supplementary-plane glyphs
are omitted to stay within the existing loader's 4096-interval safety limit;
this does not limit the separate book TTF. It installs only regular
style; bold requests use the existing regular-style fallback. It does not embed
fonts in firmware or change the font format.

The default SD folder is `fs_`; use `--sd /path/to/test-sd` for another folder.
The script backs up existing settings under `.artifacts/font-setup/`, installs
fonts under `.fonts/`, and changes only the UI font, reader font and publisher-font
preference. Publisher fonts are disabled so a book cannot override Source Han.
Language, progress and other preferences are preserved. Each file is replaced
atomically; rerun setup after an interrupted installation. Do not run it while
the simulator or reader is accessing the SD. Keep the supplied font license
notices when copying fonts to another card.

Flashing firmware does not install these SD assets. For a physical reader, open
File Transfer > USB Drive, mount its SD card, and pass that mount point to
`--sd`. The default `fs_` folder belongs to the simulator only. Safely unmount
the card before leaving USB Drive, then restart the reader so it discovers the
installed families. A boot log reporting zero font families means the assets
were not installed on the card or could not be loaded.

For the supplied files, the UI assets occupy about 7.3 MiB and the reader TTF
about 34 MiB of SD storage. The existing font loaders stream glyph data and keep
bounded caches. Each open TTF style source has a combined prefix/HVAR cache capped
at 1 MiB. HVAR stores variable-font advance adjustments; caching it avoids repeated
small SD reads during face loading and glyph rendering. The supplied Source Han
file uses 781,932 prefix bytes plus 63,297 HVAR bytes. Reader sizes and UI fallbacks
sharing a source share this allocation. Admission requires a PSRAM largest block
larger than the allocation plus 256 KiB; failed allocation or cache reads fall
back to streaming without allocating internal RAM. These files are separate from
the serial chapter cache.
Desktop tests do not establish device RAM or timing limits.

To undo the selection, choose another UI Font and Book Font in Settings,
or restore the saved settings while the application is stopped. Re-enable
Publisher Fonts if desired. Removing fonts alone causes the existing built-in
fallback; it does not restore preferences.

## Verification

Open Home, Settings, a popup and a book's reading menu. Controls should be square,
menu text should use Ark Pixel, and icons should match the previous build.
Switch between English and Simplified Chinese in Settings, restart, and check
that the selected language persists. Check long labels and missing-glyph boxes.

Read a sample containing Simplified/Traditional Chinese, Japanese, Korean and
Latin text. Book text should use Source Han, retain grayscale rendering when
enabled, and continue correctly across page turns and reopening. Test with
Publisher Fonts disabled in portrait, inverted portrait, clockwise landscape and
counterclockwise landscape. On hardware, check available internal/PSRAM largest
blocks during font loading and repeated menu/reader transitions; watch for
fallbacks, failed allocations or resets. The simulator cannot assess physical
ghosting or waveform quality; refresh behavior is unchanged by this change.
