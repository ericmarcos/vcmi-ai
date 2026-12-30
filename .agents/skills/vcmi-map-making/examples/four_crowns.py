"""Four Crowns: 72x72 with caves for four players. No two kingdoms look alike; what each gets, and how far away it is, is the same."""
from craft import army, bank, chest, shrine

NAME, SIZE, PLAYERS = "Four Crowns", 72, ["red", "blue", "tan", "green"]
DESCRIPTION = "Four kingdoms share one land and the caves below it."

AREAS = {   # x, y, relative size, terrain. The kingdoms do not sit in the corners, and they are turned a little
    "red.home": (18, 7, 1.12, "grass"), "red.first": (36, 8, .92, "snow"), "red.second": (8, 23, .92, "swamp"), "red.heart": (28, 22, 1, "grass"),
    "blue.home": (62, 18, 1.12, "grass"), "blue.first": (62, 38, .92, "rough"), "blue.second": (52, 10, .92, "snow"), "blue.heart": (52, 26, 1, "dirt"),
    "green.home": (53, 62, 1.12, "grass"), "green.first": (34, 63, .92, "sand"), "green.second": (61, 51, .92, "rough"), "green.heart": (45, 51, 1, "grass"),
    "tan.home": (8, 51, 1.12, "grass"), "tan.first": (8, 35, .92, "swamp"), "tan.second": (18, 62, .92, "sand"), "tan.heart": (20, 44, 1, "dirt"),
    "centre": (37, 35, .95, "sand"),
}
NEXT = dict(red="blue", blue="green", green="tan", tan="red")   # each first wild borders the next kingdom's second
local = lambda red, blue, tan, green: dict(red=red, blue=blue, tan=tan, green=green)


def make(m):
    m.land(AREAS, lakes=[(40, 21, 4.2), (17, 32, 4), (55, 44, 3.6), (31, 54, 3.8)])
    for player, hero in local("valeska", "edric", "sorsha", "tyris").items():
        m.town(player, "castle", "knight", hero, stacks=dict(pikeman=24, archer=9, griffin=3), skills=dict(leadership="basic", archery="basic"),
               primary=dict(attack=2, defence=2, spellpower=1, knowledge=1), buildings=["fort", "tavern", "dwellingLvl1", "dwellingLvl2"],
               spells=["magicArrow", "bless", "haste", "slow", "cure", "blind", "lightningBolt", "fireball", "prayer", "clone"])
    links = []
    for p in PLAYERS:
        links += [(f"{p}.home", f"{p}.heart", "cobblestone", (2140, "hellHound", "swordsman", "griffin", "dendroidGuard")),
                  (f"{p}.heart", "centre", "dirt", (17500, "ogreMage", "crusader", "vampire", "genie")),
                  (f"{p}.home", f"{p}.first", "dirt", 1170), (f"{p}.home", f"{p}.second", "gravel", 1390),
                  (f"{p}.first", f"{NEXT[p]}.second", "dirt", 6300)]
    m.join(links)

    caves = {"pit": dict(x=36, y=35, r=8.5, ground="lava")}
    for p, (x, y) in local((38, 13), (57, 37), (13, 35), (34, 58)).items():
        caves |= {f"{p}.hall": dict(under=f"{p}.heart", at="+700", guard=2850), f"{p}.shaft": dict(under=f"{p}.second", at="+900", guard=1530, r=6.7),
                  f"{p}.deep": dict(x=x, y=y)}
    m.caves(caves)
    m.join([link for p in PLAYERS for link in (
        (f"{p}.hall", "pit", None, 11700), (f"{p}.hall", f"{p}.deep", None, 4170), (f"{p}.hall", f"{p}.shaft", None, 3540),
        (f"{p}.deep", f"{NEXT[p]}.shaft", None, 4130))], level=1)

    # home: what a first week needs, open to take, and weekly income
    m.each("home", "mine", "sawmill", at=450)
    m.each("home", "mine", "orePit", at=550)
    m.each("home", "mine", "goldMine", at=900, guard=(3700, "ogre", "dendroidGuard", "medusa", "basilisk"))
    m.each("home", "obelisk", at=1100)
    m.each("home", "resource", "wood", at=350, amount=6)
    m.each("home", "resource", "ore", at=450, amount=6)
    m.each("home", "treasureChest", at=700, options=chest(1))
    for kind in ("windmill", "waterWheel", "mysticalGarden", "magicWell", "redwoodObservatory"):
        m.each("home", kind)

    m.each("first", "mine", "gemPond", at="+700", guard=2200)
    m.each("first", "creatureGeneratorCommon", "griffinTower", at="+1100", guard=2300)
    m.each("first", "artifact", "breastplateOfPetrifiedWood", at="+1200", guard=3000)
    m.each("first", "resource", "gold", at="+1000", amount=700)
    m.each("first", "treasureChest", at="+900", options=chest(1))
    m.each("first", "windmill")
    m.each("first", "creatureBank", "dwarvenTreasury", options=bank(0))
    m.each("first", "shrineOfMagicLevel2", options=shrine("lightningBolt"))

    m.each("second", "mine", "crystalCavern", at="+700", guard=2300)
    m.each("second", "marlettoTower", at="+500")
    m.each("second", "artifact", "bootsOfSpeed", at="+1100", guard=2700)
    m.each("second", "treasureChest", at="+1000", options=chest(2))
    m.each("second", "temple")
    m.each("second", "creatureGeneratorCommon", local("serpentFlyHive", "tombOfSouls", "pillarOfEyes", "orcTower"), guard=3000)

    m.each("heart", "starAxis", at="+900")
    m.each("heart", "tradingPost", at="+700")
    m.each("heart", "artifact", "helmOfHeavenlyEnlightenment", at="+1300", guard=8100)
    m.each("heart", "resource", "gold", at="+1100", guard=6300, amount=3000)
    m.each("heart", "treasureChest", at="+700", options=chest(2))
    m.each("heart", "stables")
    m.each("heart", "libraryOfEnlightenment", guard=10000)
    m.each("heart", "hillFort", guard=7000)

    m.each("hall", "resource", "gold", at="+700", amount=900)
    m.each("hall", "treasureChest", at="+600", options=chest(2))
    m.each("hall", "warMachineFactory")
    m.each("hall", "creatureBank", "impCache", options=bank(1))

    m.each("deep", "mine", "sulfurDune", at="+600", guard=2850)
    m.each("deep", "resource", "gold", at="+1000", guard=18100, amount=5000)
    m.each("deep", "pandoraBox", at="+1300", guard=14000, options=dict(experience=8000))
    m.each("deep", "creatureBank", "nagaBank", options=bank(0))
    m.each("deep", "creatureGeneratorCommon", local("dragonCliffs", "dragonCave", "pyre", "hydraPond"), guard=(20000, "greenDragon", "redDragon", "firebird", "hydra"))

    m.each("shaft", "mine", "alchemistLab", at="+600", guard=4400)
    m.each("shaft", "treasureChest", at="+800", options=chest(1))
    m.each("shaft", "creatureBank", "dragonFlyHive", options=bank(0))

    m.shared("Duskhold", "pit", "town", "dungeon", hasFort=True, name="Duskhold", army=army(blackDragon=2, scorpicore=8, minotaurKing=12, medusaQueen=14, beholder=16))
    m.shared("gold mine", "centre", "mine", "goldMine", guard=(37500, "titan"))
    m.grail("centre")
    m.shared("dragon utopia", "pit", "dragonUtopia", options=bank(0))
    m.shared("box of dragons", "pit", "pandoraBox", guard=(18000, "archDevil"), creatures=[dict(type="core:goldDragon", amount=2)])
    m.shared("arena", "centre", "arena")
    m.shared("black market", "centre", "blackMarket")
