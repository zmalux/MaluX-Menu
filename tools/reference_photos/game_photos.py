"""Pictures from the game itself for the card beside the menu (vehicles, weapons, animals), on the player's own PC.

  chiev-game-pictures <game folder> <pics> tools/reference_photos/game_photos.txt     (tools/game_pictures: the player's files)
  python game_photos.py get <pics>              the few it does not find, from gta.wiki (small copies, one at a time)
  python game_photos.py make <pics> <images>    writes <images>/{vehicles,weapons,animals}/0x<id>.jpg, 480x270, and CREDITS.txt

The pictures are Rockstar Games' and never go in the repository (docs/asset-policy.md)."""
import glob
import json
import os
import re
import sys
import time
import urllib.parse
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
AGENT = {"User-Agent": "menu-picture-tool/1.0"}


def rows():
    for line in open(os.path.join(HERE, "game_photos.txt"), encoding="utf-8"):
        if line.strip() and line[0] != "#":
            yield line.rstrip("\n").split("|")


def ask(url):
    return urllib.request.urlopen(urllib.request.Request(url, headers=AGENT), timeout=30).read()


def get(pics):
    out = os.path.join(pics, "wiki")
    os.makedirs(out, exist_ok=True)
    todo = [r for r in rows() if not r[2].startswith("ui:") and not os.path.exists(os.path.join(out, r[1]))]
    urls = {}
    for i in range(0, len(todo), 50):
        q = {"action": "query", "prop": "imageinfo", "iiprop": "url", "iiurlwidth": 640, "format": "json",
             "formatversion": 2, "titles": "|".join("File:" + r[2] for r in todo[i:i + 50])}
        for p in json.loads(ask("https://gta.wiki/api.php?" + urllib.parse.urlencode(q)))["query"]["pages"]:
            if p.get("imageinfo"):
                urls[p["title"][5:].replace(" ", "_")] = p["imageinfo"][0].get("thumburl") or p["imageinfo"][0]["url"]
    for kind, key, name in todo:
        if name not in urls:
            print("no such picture:", name)
            continue
        open(os.path.join(out, key), "wb").write(ask(urls[name]))
        time.sleep(0.4)
    print(len(todo), "asked for")


def card(im, cut=False):
    """480x270, the whole picture: a 2:1 studio picture gets its own backdrop above and below, a taller one is cut."""
    from PIL import Image, ImageOps
    im = im.convert("RGBA")
    a, w, h = im.getchannel("A"), im.width - 1, im.height - 1
    if max(a.getpixel(c) for c in ((0, 0), (w, 0), (0, h), (w, h))) < 10:   # an icon: on the backdrop the game gives the weapons
        box = im.getbbox()
        icon = ImageOps.contain(im.crop(box), (400, 200), Image.LANCZOS)
        back = Image.new("RGBA", (480, 270), (208, 198, 218, 255))
        back.alpha_composite(icon, ((480 - icon.width) // 2, (270 - icon.height) // 2))
        return back.convert("RGB")
    im = im.convert("RGB")
    if im.width * 270 <= im.height * 480:
        return ImageOps.fit(im, (480, 270), Image.LANCZOS)
    h = round(im.height * 480 / im.width)
    if h < 200 or cut:
        return ImageOps.fit(im, (480, 270), Image.LANCZOS)
    im = im.resize((480, h), Image.LANCZOS)
    top = (270 - h) // 2
    out = Image.new("RGB", (480, 270))
    out.paste(im.crop((0, 0, 480, 2)).resize((480, top + 1)), (0, 0))
    out.paste(im.crop((0, h - 2, 480, h)).resize((480, 270 - top - h + 1)), (0, top + h - 1))
    out.paste(im, (0, top))
    return out


def make(pics, images):
    from PIL import Image
    jobs = {}
    for kind in ("vehicles", "weapons", "animals"):
        folder = os.path.join(pics, "game", kind)
        for n in os.listdir(folder):
            m = re.fullmatch(r"(?:0x|game_)([0-9A-F]+)\.png", n)
            if m:
                jobs[kind, m[1]] = os.path.join(folder, n)
    # the file also has a picture for every special edition; the menu asks by model only
    models = {line.split("\t")[1].upper().replace("0X", "") for db in glob.glob(os.path.join(HERE, "../../nativedb/db/*/names/vehicles.tsv"))
              for line in open(db, encoding="utf-8") if line.count("\t") > 1}
    asked = {r[1] for r in rows()}
    jobs = {j: p for j, p in jobs.items() if j[0] != "vehicles" or j[1] in models or j[1] in asked}
    wiki = 0
    for kind, key, name in rows():
        p = os.path.join(pics, "wiki", key)
        if (kind, key) not in jobs and os.path.exists(p):
            jobs[kind, key] = p
            wiki += 1
    for (kind, key), path in jobs.items():
        os.makedirs(os.path.join(images, kind), exist_ok=True)
        card(Image.open(path), kind == "animals").save(os.path.join(images, kind, "0x" + key + ".jpg"), quality=86, optimize=True)
    with open(os.path.join(images, "CREDITS.txt"), "w", encoding="utf-8", newline="\n") as f:
        f.write("The pictures of vehicles, weapons and animals are from Grand Theft Auto VI, (c) Rockstar Games: "
                "read from the game files on this PC, and these from gta.wiki:\n")
        for kind, key, name in rows():
            if not name.startswith("ui:"):
                f.write(f"{kind}/0x{key}\thttps://gta.wiki/w/File:{name}\n")
    print({k: sum(1 for j in jobs if j[0] == k) for k in ("vehicles", "weapons", "animals")}, "from the wiki:", wiki)


if __name__ == "__main__":
    {"get": get, "make": make}[sys.argv[1]](*sys.argv[2:])
