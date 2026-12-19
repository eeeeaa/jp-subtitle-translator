# JP Subtitle Translator

This is a fork of [Subtitle Generator AI](https://github.com/InboraStudio/Subtitle-Generator-AI) by Inbora Studio. It adds natural translation of Japanese videos into English subtitles, with an AI model that runs on your own computer.

This page covers only what the fork changes. For the other features, Whisper models, and general help, read the [original README](https://github.com/InboraStudio/Subtitle-Generator-AI#readme).

## What this fork adds

- **Translation with context.** A model on your own [Ollama](https://ollama.com) server reads the whole transcript and pictures from the video before it translates. It notes who the characters are and how names are spelled. After the translation, it edits the lines so that the conversation flows.
- **Your own context.** On the **Input** page, describe the video under **About this video**, or attach a cover, character sheet, or plot summary under **Context images**. Both apply to every video in the queue.
- **Restyle page.** Change the font, size, color, outline, and position of finished `.srt` files with a live preview. Export them as `.srt`, as `.ass`, or as a video with burned-in subtitles.
- **Style inside the `.srt`.** Players that read font tags, such as MPC-HC, show the font, size, color, and position that you chose.
- **Cleaner subtitles.** The app removes "Thanks for watching" lines that Whisper makes up during silence. It splits long speeches into subtitles of at most two lines.
- **One folder per video.** The transcript, the AI's notes, the translation, and the burned-in video are saved together.

The other translation languages and LibreTranslate still work as in the original. The [changelog](CHANGELOG.md) lists every change under 2.3.0 and 2.4.0.

## Translate a video

1. Install [Ollama](https://ollama.com) and download a model. A model that can read images gives the best results.
2. In **Settings**, set the spoken language to Japanese and choose a Whisper model.
3. Turn on **Translate** and set **Translator** to **Local AI (Ollama)**.
4. Under **AI Model**, choose the model that you downloaded. The default, `gemma4-jp`, is a local name and cannot be downloaded. [Tested models](#tested-models) names a model that you can download.
5. On the **Input** page, add your videos and start processing.

For a video named `Example.mp4`, you get this folder:

```text
Example/
	Example.ja.srt          the Japanese transcript
	Example.context.json    the AI's notes on characters and terms
	Example.en.srt          the English subtitles
	Example_subbed.mp4      only if you turn on burned-in subtitles
```

To correct a name, edit it in `Example.context.json`, turn on **Reuse Existing Files**, and process the video again. The app keeps the transcript and repeats only the translation.

## Tested models

This fork was tested with one model for each step:

| Step | Model | Runs in |
| --- | --- | --- |
| **Transcription** (Japanese speech to Japanese text) | [efwkjn/whisper-ja-1.5B](https://huggingface.co/efwkjn/whisper-ja-1.5B), converted to `ggml-whisper-ja-1.5B.bin` | The app, through whisper.cpp |
| **Translation** (Japanese text to English subtitles) | A community Q4_0 build of [Gemma 4 12B](https://huggingface.co/google/gemma-4-12B-it), named `gemma4-jp` | Ollama |

Other Whisper and Ollama models may work, but they were not tested with this fork.

**Transcription model.** The app needs a Whisper model in ggml format, and the model page does not offer one. Convert the model with the [whisper.cpp conversion script](https://github.com/ggml-org/whisper.cpp/tree/master/models#fine-tuned-models). Then select the `.bin` file in **Settings**.

**Translation model.** The closest model in the Ollama library is the standard build of Gemma 4 12B, which was not tested with this fork. Download it with this command, then choose it under **AI Model**:

```bash
ollama pull gemma4:12b-it-qat
```

## Limits

- The translation aims for natural English, not a word-for-word match.
- The model can misread names, especially unusual ones in images.
- Outline and bold are not stored in an `.srt`. Export an `.ass` file to keep the outline.
- If your player shows `<font ...>` as text, turn off **Style SRT Files** in **Settings**.
- This fork was built and tested only on Windows.

## Build the portable Windows app

This fork has no ready-made downloads. The downloads of the original project do not include these changes.

Install [MSYS2](https://www.msys2.org) and open its UCRT64 shell. Then run these commands:

```bash
pacman -S git mingw-w64-ucrt-x86_64-{gcc,cmake,ninja,qt6-base,qt6-tools} \
	mingw-w64-ucrt-x86_64-{shaderc,spirv-headers,vulkan-headers,vulkan-loader}
git clone https://github.com/eeeeaa/jp-subtitle-translator.git
cd jp-subtitle-translator
bash scripts/package-windows.sh
```

The script writes the portable zip to `dist/`. It also builds an installer if Inno Setup 6 is installed. For other systems, follow the [original build instructions](https://github.com/InboraStudio/Subtitle-Generator-AI#build-from-source), but clone this repository.

## Credits

[Inbora Studio](https://github.com/InboraStudio) made Subtitle Generator AI. The app uses [whisper.cpp](https://github.com/ggml-org/whisper.cpp), [Qt](https://www.qt.io), [FFmpeg](https://ffmpeg.org), and [Ollama](https://ollama.com).
