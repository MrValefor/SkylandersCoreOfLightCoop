#!/usr/bin/env python3
"""Builds the Toy Store mod's roster_tiers.json from the spec CSVs in tools/toy_store/spec.

Each CSV row names a figure the way a collector's list does ("Twin Blade Chop Chop", class
"Series 3 Core"); this maps it to the portal catalog's id and variant
(thirdparty/skylanders-portal/src/portal/skylander_catalog_data.h), so the launcher and the games
agree on what a figure is. Figures not in the CSVs are not in the output. Rows that match no
released catalog entry, or more than one, are listed under "unmatched" and left out of "figures".

Standard library only.

    python tools/toy_store/make_roster_tiers.py            # writes assets/toy_store/roster_tiers.json
    python tools/toy_store/make_roster_tiers.py --check    # fails if the file is out of date
"""

import argparse
import csv
import json
import re
import sys
import unicodedata
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SPEC = Path(__file__).resolve().parent / "spec"
CATALOG = ROOT / "thirdparty" / "skylanders-portal" / "src" / "portal" / "skylander_catalog_data.h"
OUTPUT = ROOT / "assets" / "toy_store" / "roster_tiers.json"

TIER_FILES = [
    ("starter", "starter_tier.csv"),
    ("1", "tier_1.csv"),
    ("2", "tier_2.csv"),
    ("3", "tier_3.csv"),
    ("4", "tier_4.csv"),
    ("5", "tier_5.csv"),
]
RELIC_FILE = "relics_adventures.csv"

# The spec's game column, where it differs from the catalog's game.
GAME_ALIASES = {
    "Eon's Elite (Trap Team)": "Trap Team",
    "Eon's Elite (SuperChargers)": "SuperChargers",
}

# Spec names the catalog spells another way: (game, spec name) -> catalog name.
NAME_ALIASES = {
    ("Swap Force", "Dark Mega Ram Spyro"): "Mega Ram Dark Spyro",
    ("SuperChargers", "Power Blue Trigger Happy"): "Power Blue Double Dare Trigger Happy",
}

# The campaign flag of each game, in release order (the era a figure belongs to).
ERAS = {
    "Spyro's Adventure": "ssa",
    "Giants": "giants",
    "Swap Force": "swap_force",
    "Trap Team": "trap_team",
    "SuperChargers": "superchargers",
    "Imaginators": "imaginators",
}

# Games whose toys can't be made blank (Imaginators' carry 32 bytes in sector 0 that the game checks
# and only a dump of the real toy has): "needs_dump" figures are unlocked from the owner's own dumps
# in the Toy Store's stock folder, and only while one of them is there.
NEEDS_DUMP_GAMES = {"Imaginators"}

RELIC_CATEGORIES = {
    "Utility Relic": "relic",
    "Gold Booster": "relic",
    "Adventure Key": "adventure_key",
    "Trophy": "trophy",
}


def load_catalog(path):
    text = path.read_text(encoding="utf-8")
    pattern = r'\{(\d+), (\d+), "([^"]*)", "([^"]*)", "([^"]*)"\}'
    return [
        {"id": int(i), "variant": int(v), "name": n, "game": g, "category": c}
        for i, v, n, g, c in re.findall(pattern, text)
    ]


def norm(text):
    text = text.replace("’", "'").replace("‘", "'").replace("_s ", "'s ")
    text = unicodedata.normalize("NFKD", text).encode("ascii", "ignore").decode().lower()
    text = re.sub(r"[^a-z0-9 ]", " ", text.replace("'", ""))
    return " ".join(text.split())


def figure_key(name):
    """A Skylander's name without the words the spec and the catalog put in different places."""
    n = norm(name)
    n = re.sub(r"\bseries \d\b", "", n)
    n = re.sub(r"\beons elite\b", "", n)
    n = re.sub(r"\b(mini|sidekick)\b", "", n)
    return " ".join(n.split())


def item_key(name):
    n = re.sub(r"\b1\b", "", norm(name))  # "Blue Chest 1 (Cursed Tiki Temple)"
    return " ".join(n.split())


def released(entry):
    return entry["category"] not in ("Chase Variants", "Unreleased")


def is_swapper_half(entry):
    return 1000 <= entry["id"] < 1016 or 2000 <= entry["id"] < 2016


def mod_category(entry, catalog):
    """The mod's class for a figure, from the catalog (a variant takes its base figure's)."""
    cat = entry["category"]
    if is_swapper_half(entry):
        return "swapper"
    if cat in ("Variants", "Sensei Variants", "Villain Variants"):
        bases = [c for c in catalog if c["id"] == entry["id"] and c["category"] not in
                 ("Variants", "Chase Variants", "Unreleased", "Sensei Variants", "Villain Variants")]
        if bases:
            cat = bases[0]["category"]
    return {
        "Giants": "giant",
        "Swappers": "swapper",
        "Trap Masters": "trap_master",
        "SuperChargers": "supercharger",
        "Senseis": "sensei",
        "Villain Senseis": "sensei",
        "Sensei Variants": "sensei",
        "Villain Variants": "sensei",
    }.get(cat, "skylander")


def match_figure(name, game, klass, catalog):
    name = NAME_ALIASES.get((game, name), name)
    pool = [c for c in catalog if c["game"] == game and released(c)]
    if klass in ("Swapper",) or klass == "In-Game Variant" and any(
            figure_key(c["name"]) == figure_key(name + " Top") for c in pool):
        top = [c for c in pool if figure_key(c["name"]) == figure_key(name + " Top")]
        bottom = [c for c in pool if figure_key(c["name"]) == figure_key(name + " Bottom")]
        if len(top) == 1 and len(bottom) == 1:
            return [top[0], bottom[0]]
        return None
    want = figure_key(name)
    cands = [c for c in pool if figure_key(c["name"]) == want]
    series = re.match(r"Series (\d) Core", klass)
    if klass == "Sidekick":
        cands = [c for c in cands if c["category"] == "Sidekicks"]
    elif klass == "Mini":
        cands = [c for c in cands if c["category"] == "Minis"]
    elif series:
        cands = [c for c in cands if f"(Series {series.group(1)})" in c["name"]]
    elif klass == "LightCore":
        cands = [c for c in cands if c["category"] == "LightCores"]
    elif klass == "Eon's Elite":
        cands = [c for c in cands if c["category"] == "Eon's Elite"]
    else:
        plain = [c for c in cands if "(Series" not in c["name"] and c["category"] not in
                 ("Sidekicks", "Minis", "LightCores", "Eon's Elite")]
        cands = plain or cands
    return [cands[0]] if len(cands) == 1 else None


def match_item(name, game, catalog):
    pool = [c for c in catalog if c["game"] == game and released(c) and c["category"] in ("Items", "Variants")]
    cands = [c for c in pool if item_key(c["name"]) == item_key(name)]
    # "Midnight Museum" is also sold as a LightCore item: the spec means the plain one.
    cands = [c for c in cands if "lightcore" not in norm(c["name"])] or cands
    return [cands[0]] if len(cands) == 1 else None


def read_rows(path):
    with path.open(encoding="utf-8-sig", newline="") as f:
        return [{k.strip(): (v or "").strip() for k, v in row.items() if k} for row in csv.DictReader(f)]


def build(catalog):
    figures, unmatched = [], []
    seen = {}
    for tier, file in TIER_FILES:
        for row in read_rows(SPEC / file):
            name = row["Skylander Name"]
            game = GAME_ALIASES.get(row["Game / Origin"], row["Game / Origin"])
            klass = row["Class / Category"]
            match = match_figure(name, game, klass, catalog)
            if not match:
                unmatched.append({"tier": tier, "name": name, "game": game, "class": klass})
                continue
            main = match[0]
            key = f"{main['id']}-{main['variant']}"
            if key in seen:
                unmatched.append({"tier": tier, "name": name, "game": game, "class": klass,
                                  "reason": f"duplicate of tier {seen[key]}"})
                continue
            seen[key] = tier
            figures.append({
                "key": key,
                "character_id": main["id"],
                "variant_id": main["variant"],
                "name": name,
                "catalog_name": main["name"].replace("_s ", "'s ").replace("’", "'"),
                "tier": tier,
                "element": row.get("Element", "").lower() or None,
                "game": game,
                "era": ERAS[game],
                "category": mod_category(main, catalog),
                "class": klass,
                "needs_dump": game in NEEDS_DUMP_GAMES,
                "parts": [{"character_id": c["id"], "variant_id": c["variant"], "catalog_name": c["name"]}
                          for c in match],
            })
    for row in read_rows(SPEC / RELIC_FILE):
        name, game, klass = row["Item Name"], row["Game / Origin"], row["Category"]
        match = match_item(name, game, catalog)
        if not match:
            unmatched.append({"tier": "relics", "name": name, "game": game, "class": klass})
            continue
        main = match[0]
        figures.append({
            "key": f"{main['id']}-{main['variant']}",
            "character_id": main["id"],
            "variant_id": main["variant"],
            "name": name,
            "catalog_name": main["name"],
            "tier": "relics",
            "element": None,
            "game": game,
            "era": ERAS[game],
            "category": RELIC_CATEGORIES[klass],
            "class": klass,
            "needs_dump": game in NEEDS_DUMP_GAMES,
            "parts": [{"character_id": main["id"], "variant_id": main["variant"], "catalog_name": main["name"]}],
        })
    return {
        "format": 1,
        "generated_by": "tools/toy_store/make_roster_tiers.py",
        "figures": figures,
        "unmatched": unmatched,
    }


def to_json(data):
    """One figure per line, so a diff shows which figures changed."""
    def lines(items):
        return ",\n".join("  " + json.dumps(i, ensure_ascii=False) for i in items)
    head = {k: v for k, v in data.items() if k not in ("figures", "unmatched")}
    out = "{\n" + "".join(f" {json.dumps(k)}: {json.dumps(v)},\n" for k, v in head.items())
    out += ' "figures": [\n' + lines(data["figures"]) + "\n ],\n"
    out += ' "unmatched": [\n' + lines(data["unmatched"]) + "\n ]\n}\n"
    json.loads(out)
    return out


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--catalog", type=Path, default=CATALOG)
    parser.add_argument("--output", type=Path, default=OUTPUT)
    parser.add_argument("--check", action="store_true", help="fail if the output is out of date")
    args = parser.parse_args()
    if not args.catalog.exists():
        sys.exit(f"{args.catalog} is missing: git submodule update --init")
    data = build(load_catalog(args.catalog))
    text = to_json(data)
    if args.check:
        if not args.output.exists() or args.output.read_text(encoding="utf-8") != text:
            sys.exit(f"{args.output} is out of date: run {Path(__file__).name}")
        return
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(text, encoding="utf-8", newline="\n")
    print(f"{len(data['figures'])} figures, {len(data['unmatched'])} unmatched -> {args.output}")
    for u in data["unmatched"]:
        print("  unmatched:", u)


if __name__ == "__main__":
    main()
