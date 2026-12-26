"""Builds the website: python site/build.py -> docs/. Translations are in site/texts.json."""
import html, json, pathlib, re

ROOT = pathlib.Path(__file__).resolve().parent.parent
URL = "https://umbralab42.github.io/sizetiles/"
REPO = "https://github.com/umbralab42/sizetiles"
VERSION = "v1.0.0"
KB64, KB86 = "284", "246"  # sizes of the released files
GET = f"{REPO}/releases/download/{VERSION}/"
NAMES = dict(en="English", uk="Українська", de="Deutsch", es="Español", fr="Français", it="Italiano",
             pl="Polski", pt="Português", tr="Türkçe", ja="日本語", zh="简体中文")
HTML_LANG = dict(pt="pt-BR", zh="zh-Hans")
VIEWS = ["map", "zoom", "search", "light"]
# Order and colors of file types are the same as in the program.
KINDS = dict(VIDEO="8B7CF6", DATA="A9B84C", IMAGE="EC6A9C", ARCHIVE="E8A33D", PROGRAM="E8735A",
             AUDIO="35B6C9", DOC="5B9DF0", CODE="4CC38A")

src = (ROOT / "src/lang.h").read_text("utf8")
ids = re.findall(r"S_(\w+)", src[src.index("enum Str"):src.index("S_COUNT")])
app = {m[1].lower(): dict(zip(ids, re.findall(r'^    L"(.*)",$', m[2], re.M)))
       for m in re.finditer(r"TEXT_(\w+)\[\] = \{\n(.*?)\n\};", src, re.S)}
texts = json.loads((ROOT / "site/texts.json").read_text("utf8"))
page = (ROOT / "site/page.html").read_text("utf8")


def path(lang):
    return "" if lang == "en" else lang + "/"


for lang in NAMES:
    t = {k: html.escape(v) for k, v in texts[lang].items()}
    assert t.keys() == texts["en"].keys(), lang
    a = app[lang]
    base = "" if lang == "en" else "../"
    t |= dict(
        title=html.escape(a["TITLE"]), base=base, lang=HTML_LANG.get(lang, lang), code=lang, url=URL + path(lang),
        root=URL, kb64=KB64, kb86=KB86, repo=REPO, get=GET, release=f"{REPO}/releases/tag/{VERSION}",
        alternates="\n".join(f'<link rel="alternate" hreflang="{HTML_LANG.get(l, l)}" href="{URL}{path(l)}">' for l in NAMES),
        langs="".join(f'<option value="{l}"{" selected" if l == lang else ""}>{n}</option>' for l, n in NAMES.items()),
        kinds="".join(f'<li style="--c:#{c}">{html.escape(a[k])}</li>' for k, c in KINDS.items()),
        tabs="".join(f'<button type="button" role="tab" id="t-{v}" aria-controls="shot" aria-selected="{str(v == "map").lower()}"'
                     f' tabindex="{0 if v == "map" else -1}" data-view="{v}" data-note="{t["n_" + v]}">{t["v_" + v]}</button>' for v in VIEWS),
    )
    out = re.sub(r"\{\{(\w+)\}\}", lambda m: t[m[1]], page)
    f = ROOT / "docs" / path(lang) / "index.html"
    f.parent.mkdir(exist_ok=True)
    f.write_text(out, "utf8", newline="\n")
print(len(NAMES), "pages")
