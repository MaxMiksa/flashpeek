"""Deterministic local files; no user data or network input."""
import argparse
from pathlib import Path
import random
import subprocess

from PIL import Image, ImageChops, ImageDraw


def generate(root, ffmpeg):
    root.mkdir(parents=True, exist_ok=True)
    def write(name, body):
        (root / name).write_text(body, encoding="utf-8", newline="\n")

    write("small.txt", "PREVIEW BENCHMARK CONTENT\n" + "Plain text. 中文. 0123456789.\n" * 80)
    write("code.ts", "export const benchmark = 'PREVIEW BENCHMARK CONTENT';\n" +
          "".join(f"export const row{i}: number = {i} * 3; // benchmark\n" for i in range(1400)))
    write("reading.md", "# PREVIEW BENCHMARK CONTENT\n" + "".join(
        f"\n## Section {i}\n\nA paragraph with **formatting** and [a reference][bench].\n" for i in range(740)
    ) + "\n[bench]: https://example.com\n")
    write("table.md", "# PREVIEW BENCHMARK CONTENT\n\n| Line | Text |\n| --- | --- |\n" +
          "".join(f"| {i} | Repeated benchmark payload |\n" for i in range(600)))
    entry = b"INFO  PREVIEW BENCHMARK CONTENT  status=200  elapsed=038ms  message=fixture\n"
    for mb in (8, 32):
        size = mb * 1024 * 1024
        (root / f"log-{mb}m.log").write_bytes((entry * (size // len(entry) + 1))[:size])

    def picture(name, w, h, index=0, alpha=False):
        palette = [(201, 54, 155), (16, 165, 138), (223, 108, 29), (76, 99, 213)]
        image = Image.new("RGB", (w, h), palette[index % len(palette)])
        draw = ImageDraw.Draw(image)
        rng = random.Random(55119 + index)
        for _ in range(240):
            x, y = rng.randrange(w), rng.randrange(h)
            draw.rectangle((x, y, min(w, x + w//8), min(h, y + h//13)),
                           tuple(rng.randrange(256) for _ in range(3)))
        if w >= 3800:
            # A bounded high-entropy patch prevents a 12 MP test image from
            # compressing to the size of an icon; the center stays identifiable.
            tw, th = w//3, h//2
            noise = Image.frombytes("L", (tw, th), rng.randbytes(tw*th))
            patch = image.crop((w-tw, h-th, w, h))
            image.paste(ImageChops.blend(patch, noise.convert("RGB"), .33), (w-tw, h-th))
        draw.rectangle((w//3, h//3, w*2//3, h*2//3), fill=palette[index % len(palette)])
        draw.text((w//2, h//2), str(index), anchor="mm", font_size=max(20, w//14), fill="white")
        if alpha:
            mask = Image.new("L", (w, h), 255)
            pen = ImageDraw.Draw(mask)
            pen.ellipse((0, 0, w//5, h//5), fill=0)
            pen.rectangle((w//5, 0, w//2, h//4), fill=120)
            image.putalpha(mask)
        if name.endswith(".jpg"):
            image.save(root / name, quality=90, subsampling=0)
        else:
            image.save(root / name, compress_level=6)
        return image

    picture("small.png", 960, 720, 7, True)
    picture("large.png", 4000, 3000, 8, True)
    picture("large.jpg", 4000, 3000, 9)
    picture("oversize.jpg", 6000, 4000, 10)
    orientation = picture("orientation.jpg", 1800, 1100, 12)
    ImageDraw.Draw(orientation).text((120, 170), "TOP LEFT BEFORE ROTATION", fill="white", font_size=70)
    exif = Image.Exif()
    exif[274] = 6  # Display with a 90-degree clockwise rotation.
    orientation.save(root / "orientation.jpg", quality=90, exif=exif)
    for i in range(6):
        picture(f"switch-{i}.jpg", 4000, 3000, i)
    poster = picture("video-source.png", 3840, 2160, 11)
    if ffmpeg:
        subprocess.run([ffmpeg, "-v", "error", "-y", "-loop", "1", "-framerate", "15",
                        "-i", str(root / "video-source.png"), "-t", "2", "-an", "-c:v", "libx264",
                        "-threads", "4", "-preset", "veryfast", "-pix_fmt", "yuv420p",
                        "-movflags", "+faststart", str(root / "video-4k.mp4")], check=True)
    poster.convert("RGB").save(root / "document.pdf", resolution=120)
    (root / "broken.png").write_bytes(b"\x89PNG\r\n\x1a\ninvalid benchmark fixture")
    (root / "unsupported.bin").write_bytes(bytes(range(256)) * 32)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("directory", type=Path)
    parser.add_argument("--ffmpeg", default="ffmpeg")
    args = parser.parse_args()
    generate(args.directory.resolve(), args.ffmpeg)
