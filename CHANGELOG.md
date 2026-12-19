# Changelog

All notable changes to Subtitle Generator AI. The release workflow copies the
section for each tag into the GitHub release notes.

## [2.4.0] - 2026-12-20

### New
- **Restyle** page: load finished `.srt` files, change font, size, color, outline
  and position with a live preview, and export them as `.srt`, `.ass` or a video
  with the subtitles burned in.
- **Context images** on the Input page: attach a cover, character sheet or plot
  summary. The AI translator reads names and story from it. Images added later
  extend an existing `.context.json` without changing what is in it.
- **Style SRT Files** (Settings > Export, on by default) puts the font, size,
  color and position into the `.srt`.

### Fixed
- Subtitles ignored the chosen size in players, because the `.srt` did not
  contain it.
- "Thanks for watching" and similar lines that Whisper makes up in silence are
  left out, also when an existing transcript is reused.
- A long speech no longer fills the screen. It becomes several subtitles of two
  lines that share its time.
- The style preview showed the text bold and larger than the result.

### Changed
- Everything made from a video goes into a folder named after it. With **Reuse
  Existing Files** on, files from before are moved there.

## [2.3.0] - 2026-12-19

### New
- **Local AI translator**: one run now goes from video to transcript to natural
  subtitles in another language, using a model on your own
  [Ollama](https://ollama.com) server. It reads the whole transcript and
  pictures from the video to learn who is who and how names are spelled,
  translates every line, then edits the result so the conversation flows.
  - No line is skipped: the model has to answer every line, and one that still
    fails keeps its original text.
  - Saves the transcript (`name.ja.srt`), the AI's notes (`name.context.json`)
    and the translation (`name.en.srt`).
  - **Reuse Existing Files** continues from a saved transcript and notes, so a
    wrong name can be corrected by hand without transcribing again.
  - **About this video** on the Input page gives the translator a title,
    character names or genre.
  - On Windows, an Ollama server inside WSL is started when needed.
- `translate_srt`, the same translator for existing `.srt` files on the command
  line (build with `-DBUILD_TOOLS=ON`).

### Changed
- Settings > **Translator** chooses between Local AI and LibreTranslate. If
  translation was already on, LibreTranslate stays selected.
- Subtitle files are written in one step, so a crash or a full disk no longer
  leaves half a file.

## [2.2.2] - 2026-12-05

### Fixed
- **The app closed right after "Extracting audio" (5%)** on some PCs, as soon
  as the Whisper model started loading. Two causes are fixed:
  - **Older or low-power CPUs** without AVX2 (Intel before 2013, many Pentium,
    Celeron and Atom chips) hit an "illegal instruction". Windows and Linux
    builds now ship a version of the AI engine for every CPU generation, from
    SSE4.2 to AVX-512, and load the fastest one the processor supports. The log
    shows which one (`CPU backend: ggml-cpu-…`).
  - **A faulty graphics driver** could crash the app while setting up the GPU.
    If that happens, the next start switches to the CPU automatically and says
    so.

### New
- **Use GPU** switch in Settings. Turn it off to always transcribe on the CPU;
  the GPU driver is then not loaded at all.

## [2.2.1] - 2026-12-03

### Fixed
- Whisper models failed to load ("Could not load transcription model") when
  the model folder path contained characters outside the system's ANSI code
  page, most often a Windows user name in another script (e.g. Chinese,
  Japanese, Cyrillic or Arabic) on an English-locale PC. Models are now read
  with Unicode-safe file access on every platform.
- A clear "Model file not found" message instead of a generic load failure
  when the selected model file is missing.

## [2.2.0] - 2026-12-03

### New
- **New app icon**: a white video screen with an orange audio waveform turning
  into subtitle lines, plus an AI sparkle. Used for the window and title bar,
  the About page, the Windows `.exe` and installer, the macOS Dock/Finder
  (`.icns` in the app bundle, previously no icon at all) and the Linux AppImage.
- The Windows `.exe` now shows the real version in Explorer → Properties →
  Details (it used to be empty), and it follows the release tag.
- Release notes are now taken from this changelog.

### Fixed
- **Stop now really stops**: cancelling a batch, or quitting during one, now
  kills the running FFmpeg process and aborts Whisper transcription. Before,
  the current file kept processing in the background after the window closed,
  holding the output files and using the CPU/GPU for up to hours.
- Possible crash when closing the main window.
- Possible crash or false "FFmpeg not found" on the first batch when
  **Parallel jobs** was 2 or more.
- Burning subtitles failed for videos with an odd width or height
  (e.g. 1080×1351 phone crops): frames are now rounded to even dimensions.
- Files with the same name (`S1/ep01.mp4` and `S2/ep01.mp4`, or `talk.mp4` and
  `talk.mkv`) no longer overwrite each other's `.srt` / `_subbed.mp4`; the
  second one is saved as `ep01 (2).srt`.
- Translation no longer hangs forever if the translation server stops
  answering (30 s timeout; after 3 failures in a row the original text is
  kept).
- A model download that ran out of disk space or was cut off is no longer
  reported as "downloaded successfully" with a broken model file.
- Two copies of the app running at the same time no longer overwrite each
  other's temporary audio and subtitle files.
- Temporary audio is cleaned up when a job is cancelled.

## [2.1.1]

- Vulkan GPU acceleration in the Windows build.
- Burn-in fixes for videos with data tracks, attachments and bitmap subtitles.
- Linux AppImage and macOS (Apple Silicon and Intel) DMG builds attached to
  every release automatically.

## [2.1.0]

- GPU support fixes, burn-in failure fixes, and building from source without
  fetching whisper.cpp by hand.
