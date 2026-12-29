"""Deterministic local files; no user data or network input."""
import argparse
from pathlib import Path
import random
import shutil
import subprocess
from zipfile import ZipFile, ZIP_DEFLATED

from PIL import Image, ImageChops, ImageDraw


def generate(root, ffmpeg):
    root.mkdir(parents=True, exist_ok=True)
    def write(name, body):
        (root / name).write_text(body, encoding="utf-8", newline="\n")

    write("small.txt", "PREVIEW BENCHMARK CONTENT\n" + "Plain text. 中文. 0123456789.\n" * 80)
    shutil.copyfile(Path(__file__).with_name("word97.doc"), root / "word97.doc")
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
        # The original UHD file now qualifies for playback. Exercise the real
        # still fallback separately with a 4096-wide frame above 9 MP.
        subprocess.run([ffmpeg, "-v", "error", "-y", "-i", str(root / "video-source.png"),
                        "-vf", "scale=4096:2304", "-c:v", "libx264", "-threads", "4",
                        "-pix_fmt", "yuv420p", str(root / "video-4k-poster.mp4")], check=True)
    poster.convert("RGB").save(root / "document.pdf", resolution=120)
    (root / "broken.png").write_bytes(b"\x89PNG\r\n\x1a\ninvalid benchmark fixture")
    (root / "unsupported.bin").write_bytes(bytes(range(256)) * 32)
    office(root)
    folder = root / "folder-overview"
    folder.mkdir()
    with ZipFile(root / "archive.zip", "w", ZIP_DEFLATED) as archive:
        for i in range(12):
            name = f"section-{i:02}"
            sub = folder / name
            sub.mkdir()
            archive.writestr(name + "/", "")
            for j in range(25):
                filename = f"entry-{j:02}.txt"
                body = f"PREVIEW BENCHMARK CONTENT {i}/{j}\n" * 16
                (sub / filename).write_text(body, encoding="utf-8", newline="\n")
                archive.writestr(f"{name}/{filename}", body)
    subprocess.run([ffmpeg, "-v", "error", "-y", "-f", "lavfi", "-i",
                    "sine=frequency=440:sample_rate=48000:duration=6", "-af", "volume=0.5",
                    "-c:a", "pcm_s16le", str(root / "audio.wav")], check=True)
    for label, size in (("video-playback","1920x1080"),("playback-uhd","3840x2160")):
        subprocess.run([ffmpeg, "-v", "error", "-y", "-f", "lavfi", "-i",
                    f"color=c=red:s={size}:r=24:d=0.75", "-f", "lavfi", "-i",
                    f"color=c=blue:s={size}:r=24:d=0.75",
                    "-filter_complex", "[0:v][1:v]concat=n=2:v=1:a=0", "-an", "-c:v", "libx264",
                    "-threads", "4", "-preset", "veryfast", "-pix_fmt", "yuv420p",
                    "-movflags", "+faststart", str(root / (label+".mp4"))], check=True)


def office(root):
    schema = "http://schemas.openxmlformats.org/"
    w = schema + "wordprocessingml/2006/main"
    s = schema + "spreadsheetml/2006/main"
    p = schema + "presentationml/2006/main"
    a = schema + "drawingml/2006/main"
    r = schema + "officeDocument/2006/relationships"

    def rels(links):
        return f'<Relationships xmlns="{schema}package/2006/relationships">' + "".join(
            f'<Relationship Id="r{i}" Type="{r}/{kind}" Target="{target}"/>'
            for i, (kind, target) in enumerate(links, 1)) + "</Relationships>"

    def package(name, main, family, parts, extra=()):
        content = "application/vnd.openxmlformats-officedocument."
        overrides = [(main, content + family + ".main+xml"), *extra]
        types = f'<Types xmlns="{schema}package/2006/content-types">' + (
            '<Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/>'
            '<Default Extension="xml" ContentType="application/xml"/>') + "".join(
                f'<Override PartName="/{path}" ContentType="{kind}"/>' for path, kind in overrides) + "</Types>"
        with ZipFile(root / name, "w", ZIP_DEFLATED) as archive:
            archive.writestr("[Content_Types].xml", types)
            archive.writestr("_rels/.rels", rels([("officeDocument", main)]))
            for path, body in parts.items():
                archive.writestr(path, body)

    paras = "".join(
        f'<w:p><w:r><w:t>PREVIEW BENCHMARK CONTENT · Section {i} · 中文示例</w:t></w:r></w:p>'
        for i in range(180))
    package("document.docx", "word/document.xml", "wordprocessingml.document", {
        "word/document.xml": f'<w:document xmlns:w="{w}"><w:body>{paras}</w:body></w:document>'})
    sheets = [(f"Sheet {i}", f"worksheets/sheet{i}.xml") for i in range(1, 4)]
    entries = "".join(f'<sheet name="{name}" sheetId="{i}" r:id="r{i}"/>'
                      for i, (name, _) in enumerate(sheets, 1))
    workbook = {"xl/workbook.xml": f'<workbook xmlns="{s}" xmlns:r="{r}"><sheets>{entries}</sheets></workbook>',
                "xl/_rels/workbook.xml.rels": rels([("worksheet", path) for _, path in sheets])}
    rows = "".join(f'<row r="{i}">' + "".join(
        f'<c r="{chr(65 + j)}{i}"><v>{i * (j + 1)}</v></c>' for j in range(8)) + "</row>"
        for i in range(1, 61))
    for _, path in sheets:
        workbook["xl/" + path] = f'<worksheet xmlns="{s}"><dimension ref="A1:H60"/><sheetData>{rows}</sheetData></worksheet>'
    package("workbook.xlsx", "xl/workbook.xml", "spreadsheetml.sheet", workbook,
            [("xl/" + path, "application/vnd.openxmlformats-officedocument.spreadsheetml.worksheet+xml") for _, path in sheets])
    slides = [f"slides/slide{i}.xml" for i in range(1, 13)]
    ids = "".join(f'<p:sldId id="{255+i}" r:id="r{i}"/>' for i in range(1, 13))
    deck = {"ppt/presentation.xml": f'<p:presentation xmlns:p="{p}" xmlns:r="{r}"><p:sldIdLst>{ids}</p:sldIdLst></p:presentation>',
            "ppt/_rels/presentation.xml.rels": rels([("slide", path) for path in slides])}
    for i, path in enumerate(slides, 1):
        points = "".join(f'<a:p><a:r><a:t>Benchmark point {j}</a:t></a:r></a:p>' for j in range(1, 7))
        deck["ppt/" + path] = (
            f'<p:sld xmlns:p="{p}" xmlns:a="{a}"><p:cSld><p:spTree><p:sp>'
            f'<p:nvSpPr><p:nvPr><p:ph type="title"/></p:nvPr></p:nvSpPr><p:txBody>'
            f'<a:p><a:r><a:t>Benchmark slide {i}</a:t></a:r></a:p>{points}</p:txBody></p:sp>'
            f'</p:spTree></p:cSld></p:sld>')
    package("slides.pptx", "ppt/presentation.xml", "presentationml.presentation", deck,
            [("ppt/" + path, "application/vnd.openxmlformats-officedocument.presentationml.slide+xml") for path in slides])


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("directory", type=Path)
    parser.add_argument("--ffmpeg", default="ffmpeg")
    args = parser.parse_args()
    generate(args.directory.resolve(), args.ffmpeg)
