"""Two Vales: a small map for two players without an underground level."""
from craft import army, bank, chest, shrine

NAME, SIZE, PLAYERS = "Two Vales", 36, ["red", "blue"]
DESCRIPTION = "Two lords share one valley, and the river lands between them are worth more than either half."

AREAS = {   # x, y, relative size, terrain
    "red.home": (7, 8, 1.1, "grass"), "red.wild": (8, 26, 1, "swamp"),
    "blue.home": (28, 28, 1.1, "grass"), "blue.wild": (28, 10, 1, "rough"),
    "middle": (18, 18, .8, "dirt"),
}


def make(m):
    m.land(AREAS, lakes=[(18, 4, 2.6)])
    for player, hero in dict(red="valeska", blue="edric").items():
        m.town(player, "castle", "knight", hero, stacks=dict(pikeman=24, archer=9, griffin=3),
               skills=dict(leadership="basic", archery="basic"), primary=dict(attack=2, defence=2, spellpower=1, knowledge=1),
               buildings=["fort", "tavern", "dwellingLvl1", "dwellingLvl2"], spells=["magicArrow", "bless", "haste", "slow", "cure"])
    m.join([(f"{p}.home", f"{p}.wild", "dirt", 1300) for p in PLAYERS] + [(f"{p}.home", "middle", "cobblestone", 2600) for p in PLAYERS]
           + [("red.wild", "middle", None, 3400), ("blue.wild", "middle", None, 3400)])

    m.each("home", "mine", "sawmill", at=400)
    m.each("home", "mine", "orePit", at=500)
    m.each("home", "resource", "wood", at=300, amount=5)
    m.each("home", "resource", "ore", at=450, amount=5)
    m.each("home", "treasureChest", at=600, options=chest(1))
    m.each("home", "windmill")

    m.each("wild", "mine", dict(red="crystalCavern", blue="gemPond"), at="+500", guard=(2300, "dwarf", "lizardman"))
    m.each("wild", "creatureGeneratorCommon", "griffinTower", at="+700", guard=2400)
    m.each("wild", "artifact", "bootsOfSpeed", at="+900", guard=(3000, "ironGolem", "gorgon"))
    m.each("wild", "treasureChest", at="+600", options=chest(2))
    m.each("wild", "resource", "gold", at="+400", amount=700)
    m.each("wild", "shrineOfMagicLevel1", options=shrine("shield"))
    m.each("wild", "creatureBank", "dwarvenTreasury", options=bank(0))

    m.shared("gold mine", "middle", "mine", "goldMine", guard=(7000, "cyclop"))
    m.shared("box", "middle", "pandoraBox", guard=(9000, "wyvern"), options=dict(experience=5000))
