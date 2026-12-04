"""Generates svg/emoji_names/<language>.json, the emoji names and search keywords of the clipboard emoji page.

Reads the emoji of svg/emoji_groups.json and the CLDR annotations of the interface languages.
Pass CLDR's common/ folder (from cldr-common-<version>.zip at https://unicode.org/Public/cldr/):
    python scripts/generate_emoji_names.py <cldr>/common 49
"""
import json
import pathlib
import sys
import xml.etree.ElementTree as ET

ROOT = pathlib.Path(__file__).resolve().parent.parent.parent
GROUPS = ROOT / "svg" / "emoji_groups.json"
TARGET_DIR = ROOT / "svg" / "emoji_names"
# Interface language code -> CLDR locale.
LOCALES = {"zh": "zh", "zh_TW": "zh_Hant", "en": "en", "ja": "ja", "ko": "ko", "ru": "ru"}
# CLDR keys leave out the emoji presentation selector that emoji_groups.json keeps.
VS16 = chr(0xFE0F)


def read_annotations(path):
    names, keywords = {}, {}
    for node in ET.parse(path).getroot().iter("annotation"):
        text = (node.text or "").strip()
        if not text or text == "↑↑↑":
            continue
        cp = node.get("cp", "")
        if node.get("type") == "tts":
            names[cp] = text
        else:
            keywords[cp] = [part.strip() for part in text.split("|") if part.strip()]
    return names, keywords


def locale_table(common, locale):
    names, keywords = {}, {}
    for folder in ("annotations", "annotationsDerived"):
        n, k = read_annotations(common / folder / f"{locale}.xml")
        names.update(n)
        keywords.update(k)
    return names, keywords


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    common, version = pathlib.Path(sys.argv[1]), sys.argv[2]
    groups = json.loads(GROUPS.read_text(encoding="utf-8"))
    emojis = [e for group in groups["order"] for e in groups["groups"][group]]
    TARGET_DIR.mkdir(exist_ok=True)
    for lang, locale in LOCALES.items():
        names, keywords = locale_table(common, locale)
        entries, missing = {}, []
        for emoji in emojis:
            key = emoji.replace(VS16, "")
            name = names.get(emoji) or names.get(key)
            if not name:
                missing.append(emoji)
                continue
            words = [w for w in keywords.get(emoji) or keywords.get(key) or [] if w != name]
            # The name first, then the keywords; the page shows the first part as the tooltip.
            entries[emoji] = "|".join([name] + words)
        target = TARGET_DIR / f"{lang}.json"
        text = json.dumps({"cldr": version, "names": entries}, ensure_ascii=False, separators=(",", ":"))
        target.write_text(text + "\n", encoding="utf-8", newline="\n")
        print(f"{lang}: {len(entries)} named, {len(missing)} without a name -> {target.relative_to(ROOT)} ({target.stat().st_size} bytes)")


if __name__ == "__main__":
    main()
