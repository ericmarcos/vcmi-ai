"""The Last City of Aurelon: 72x72 with caves for three players with different factions. Whoever takes the city below wins at once.
In 40 games of 56 days of the built-in AI red won 12, blue 10, tan 7. Armies were less even: on day 21 about 20,000, 32,000 and 26,000."""
from craft import army, bank, chest, shrine, text

NAME, SIZE, PLAYERS = "The Last City of Aurelon", 72, ["red", "blue", "tan"]
DESCRIPTION = ("The empire of Aurelon has fallen. Its last city lies in ruins beneath the earth, and the dead of its legions still hold the walls. "
               "Whoever captures the city of Aurelon wins at once.")
VICTORY = "Capture the city of Aurelon, or defeat all enemies"

AREAS = {   # x, y, relative size, terrain
    "red.home": (15, 13, 1.1, "grass"), "red.first": (37, 8, .95, "snow"), "red.second": (8, 32, .9, "swamp"), "red.heart": (27, 25, 1, "grass"),
    "blue.home": (60, 22, 1.12, "dirt"), "blue.first": (61, 43, .9, "rough"), "blue.second": (54, 8, .95, "snow"), "blue.heart": (47, 29, 1, "rough"),
    "tan.home": (28, 62, 1.12, "dirt"), "tan.first": (10, 52, .95, "sand"), "tan.second": (53, 61, .95, "swamp"), "tan.heart": (31, 46, 1, "dirt"),
    "centre": (38, 36, .85, "sand"),
}
NEXT = dict(red="blue", blue="tan", tan="red")   # each first wild borders the next realm's second
own = lambda red, blue, tan: dict(red=red, blue=blue, tan=tan)
SPELLS = ["magicArrow", "bless", "haste", "slow", "cure", "blind", "lightningBolt", "fireball", "prayer", "chainLightning"]
CITY = "Aurelon"


def make(m):
    m.land(AREAS, lakes=[(22, 40, 3.6), (48, 46, 4), (46, 16, 3.2)])
    heroes = own(("rampart", "ranger", "ivor", dict(centaur=18, dwarf=9, woodElf=4), dict(archery="basic", armorer="basic")),
                 ("dungeon", "overlord", "lorelei", dict(troglodyte=30, harpy=9, beholder=3), dict(offence="basic", armorer="basic")),
                 ("necropolis", "deathknight", "charna", dict(skeleton=30, walkingDead=14, wight=4), dict(necromancy="basic", armorer="basic")))
    for p, (faction, kind, hero, stacks, skills) in heroes.items():
        m.town(p, faction, kind, hero, stacks=stacks, skills=skills, primary=dict(attack=2, defence=2, spellpower=1, knowledge=1),
               buildings=["fort", "tavern", "dwellingLvl1", "dwellingLvl2"], spells=SPELLS)
    links = []
    for p in PLAYERS:
        links += [(f"{p}.home", f"{p}.heart", "cobblestone", (2100, "hellHound", "swordsman", "monk")),
                  (f"{p}.heart", "centre", "dirt", (14000, "ogreMage", "crusader", "genie")),
                  (f"{p}.home", f"{p}.first", "dirt", 1300), (f"{p}.home", f"{p}.second", "gravel", 1400),
                  (f"{p}.first", f"{NEXT[p]}.second", "dirt", 6300)]
    m.join(links)

    caves = {"ruin": dict(x=38, y=36, r=9, ground="lava")}
    for p, (x, y) in own((36, 13), (59, 40), (13, 50)).items():
        caves |= {f"{p}.hall": dict(under=f"{p}.heart", at="+600", guard=2900), f"{p}.shaft": dict(under=f"{p}.second", at="+800", guard=2000, r=6.8),
                  f"{p}.deep": dict(x=x, y=y, r=7.5)}
    m.caves(caves)
    m.join([link for p in PLAYERS for link in (
        (f"{p}.hall", "ruin", "cobblestone", (16000, "dreadKnight", "powerLich", "vampireLord")), (f"{p}.hall", f"{p}.deep", None, 4200),
        (f"{p}.hall", f"{p}.shaft", None, 3500), (f"{p}.deep", f"{NEXT[p]}.shaft", None, 4200))], level=1)

    # home: the first week, open to take
    m.each("home", "mine", "sawmill", at=450)
    m.each("home", "mine", "orePit", at=550)
    m.each("home", "mine", "goldMine", at=900, guard=3700)
    m.each("home", "resource", "wood", at=350, amount=6)
    m.each("home", "resource", "ore", at=450, amount=6)
    m.each("home", "resource", "gold", at=600, amount=600)
    m.each("home", "treasureChest", at=700, options=chest(1))
    m.each("home", "creatureGeneratorCommon", own("centaurStables", "warren", "cursedTemple"), at=800)
    for kind in ("windmill", "waterWheel", "mysticalGarden", "magicWell", "redwoodObservatory", "obelisk"):
        m.each("home", kind)

    m.each("first", "mine", "gemPond", at="+500", guard=2300)
    m.each("first", "creatureGeneratorCommon", own("dwarfCottage", "harpyLoft", "graveyard"), at="+800", guard=2300)
    m.each("first", "artifact", "breastplateOfPetrifiedWood", at="+900", guard=3000)
    m.each("first", "resource", "gold", at="+600", amount=700)
    m.each("first", "treasureChest", at="+700", options=chest(1))
    m.each("first", "creatureBank", "dwarvenTreasury", options=bank(0))
    m.each("first", "shrineOfMagicLevel2", options=shrine("lightningBolt"))
    m.each("first", "learningStone")

    m.each("second", "mine", "crystalCavern", at="+500", guard=2400)
    m.each("second", "creatureGeneratorCommon", own("homestead", "pillarOfEyes", "tombOfSouls"), at="+700", guard=3000)
    m.each("second", "artifact", "bootsOfSpeed", at="+900", guard=2800)
    m.each("second", "treasureChest", at="+800", options=chest(2))
    m.each("second", "marlettoTower", at="+400")
    m.each("second", "temple")
    m.each("second", "shrineOfMagicLevel1", options=shrine("shield"))
    m.each("second", "resource", "mercury", at="+600", amount=5)

    m.each("heart", "creatureGeneratorCommon", own("enchantedSpring", "medusaChapel", "estate"), at="+800", guard=5000)
    m.each("heart", "artifact", "helmOfHeavenlyEnlightenment", at="+1000", guard=8000)
    m.each("heart", "resource", "gold", at="+900", guard=6000, amount=3000)
    m.each("heart", "treasureChest", at="+500", options=chest(2))
    m.each("heart", "starAxis", at="+700")
    m.each("heart", "tradingPost", at="+600")
    m.each("heart", "libraryOfEnlightenment", guard=10000)
    m.each("heart", "hillFort", guard=7000)
    m.each("heart", "stables")
    m.each("heart", "obelisk")

    m.each("hall", "mine", "sulfurDune", at="+400", guard=3500)
    m.each("hall", "resource", "gold", at="+600", amount=900)
    m.each("hall", "treasureChest", at="+500", options=chest(2))
    m.each("hall", "warMachineFactory")
    m.each("hall", "creatureBank", "impCache", options=bank(1))
    m.each("hall", "warriorTomb")

    m.each("deep", "resource", "gold", at="+700", guard=14000, amount=5000)
    m.each("deep", "pandoraBox", at="+900", guard=15000, options=dict(experience=10000))
    m.each("deep", "creatureBank", "medusaStore", options=bank(1))
    m.each("deep", "creatureGeneratorCommon", own("dragonCliffs", "dragonCave", "dragonVault"), guard=18000)
    m.each("deep", "resource", "crystal", at="+500", amount=5)
    m.each("deep", "treasureChest", at="+600", options=chest(2))
    m.each("deep", "schoolOfWar")

    m.each("shaft", "mine", "alchemistLab", at="+500", guard=3500)
    m.each("shaft", "treasureChest", at="+600", options=chest(1))
    m.each("shaft", "resource", "sulfur", at="+400", amount=5)
    m.each("shaft", "creatureBank", "dragonFlyHive", options=bank(0))
    m.each("shaft", "campfire")

    # the fallen city and what is left around it
    m.shared(CITY, "ruin", "town", "castle", name=CITY, hasFort=True, buildings=dict(allOf=["core:fort", "core:citadel", "core:tavern"]),
             army=army(ghostDragon=2, dreadKnight=6, powerLich=10, vampireLord=14, wraith=20, skeletonWarrior=80))
    m.shared("imperial vault", "ruin", "dragonUtopia", options=bank(0))
    m.shared("relic of the emperor", "ruin", "artifact", "titansGladius", guard=(22000, "archDevil"))
    m.shared("gold mine", "centre", "mine", "goldMine", guard=(30000, "titan"))
    m.grail("centre")
    m.shared("arena", "centre", "arena", guard=12000)
    m.shared("black market", "centre", "blackMarket")
    m.shared("tavern of the road", "centre", "tavern")


def finished(m):
    city = next(o for o in m.objects if o["type"] == "town" and (o.get("options") or {}).get("name") == CITY)
    m.goals["aurelon"] = dict(
        condition=["controlCurrent", dict(type="core:town", position=[city["x"], city["y"], city["l"]])],
        description=text("Capture the fallen city of Aurelon"), message=text("The last city of the empire is yours."),
        effect=dict(type="victory", messageToSend=text("Another lord has taken the last city of Aurelon.")))
