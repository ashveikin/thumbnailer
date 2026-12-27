# thumbnailer

Generate PNG thumbnails for media using FFmpeg libraries and OpenSSL.
This project copies the functionality of `libgnome-desktop` thumbnailing library used in different file managers, like for example default file manager in linux mint Nemo.

The purpose of this project is to learn how to integrate FFmpeg into my own program and use FFmpeg as a library and not a CLI tool.
Most of the code was copied from this [guide](https://github.com/leandromoreira/ffmpeg-libav-tutorial/tree/master) chapter 0.

## Functionality

- Supports video and image formats handled by installed FFmpeg libraries.
- Adds black filmstrip sidebars (`10 px` each side) for video
- Saves output as `<md5>.png` in cwd, where `<md5>` is the MD5 hash of the file URI (`file://<abs_path>`)

## Showcase

This is how generated output looks like:

![Showcase](./showcase-v2.png)

## Dependencies

Ubuntu/Debian:

```bash
sudo apt-get install -y gcc make libssl-dev libavformat-dev libavcodec-dev libavutil-dev libswscale-dev libavfilter-dev
```

## Build

```bash
make
```

Clean build artifacts:

```bash
make clean
```

## Usage

```bash
./thumbnailer <media-file>
```

Outputs `<md5>.png` in current working directory.
