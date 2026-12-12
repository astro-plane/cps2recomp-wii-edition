# Years, blurbs and signature moves for the launcher's info screen (games without an entry get a plain line)
YEARS = {"avsp": 1994, "cybots": 1995, "dimahoo": 2000, "dino": 1993, "dstlk": 1994, "gigawing": 1999, "hsf2": 2004, "msh": 1995,
         "mshvsf": 1997, "mvsc": 1998, "nwarr": 1995, "pocket_fighter": 1997, "progear": 2001, "punisher": 1993, "puzzle_fighter": 1996,
         "sf2": 1991, "sf2ce": 1992, "sf2hf": 1992, "sf2hf_csl": 1992, "sf2hf_cslr": 1992, "sfa": 1995, "sfa2": 1996, "sfa3": 1998,
         "sfz2al": 1996, "ssf2": 1993, "ssf2t": 1994, "vampire_savior": 1997, "vhunt2": 1997, "vsav2": 1997, "vsav_definitive": 1997,
         "xmcota": 1994, "xmvsf": 1996}
BLURBS = {
 "ffight": {"desc": "Mayor Haggar, Cody and Guy battle the Mad Gear Gang across Metro City to rescue Jessica.",
   "moves": [("Double Lariat / Hurricane Kick", "Attack + Jump"), ("Piledriver (Haggar)", "Grab, Jump, Attack"), ("Knee Bash (Cody)", "Grab, Up/Down + Attack"), ("Wall Jump Kick (Guy)", "Jump at wall, Attack")]},
 "ghouls": {"desc": "Sir Arthur returns to rescue Princess Prin-Prin's soul from Lucifer, with magic armour and weapon spells.",
   "moves": [("Up / Down Throw", "Up or Down (air) + Attack"), ("Armour Magic Charge", "Hold Attack, release"), ("Rapid Fire", "Tap Attack")]},
 "punisher": {"desc": "Frank Castle and Nick Fury take on the Kingpin with firearms, grenades and street weapons.",
   "moves": [("Quick Draw Shot", "Automatic when enemies draw"), ("Grenade Toss", "Jump + Attack, standing"), ("Izuna Drop", "Grab, Jump, Attack")]},
 "dino": {"desc": "Jack Tenrec and Hannah Dundee protect the dinosaurs from the Black Marketeers, with driving stages.",
   "moves": [("Spiral Uppercut", "Down, Up + Attack"), ("Dash Tackle", "Forward, Forward + Attack"), ("Desperation Spin", "Attack + Jump")]},
 "mvsc": {"desc": "2-on-2 crossover tag-team action with Variable Cross team-ups, assists and screen-filling Hyper Combos.",
   "moves": [("Hyper Combo", "Down, Fwd + 2 Punches or Kicks"), ("Variable Cross", "Down, Back + HP + HK"), ("Tag Switch", "HP + HK"), ("Partner Assist", "MP + MK")]},
 "sfa3": {"desc": "Pick A-ISM, V-ISM or X-ISM across a 28-fighter roster with Guard Crush gauges and Dramatic Battles.",
   "moves": [("Shinku Hadoken", "Down, Fwd x2 + Punch"), ("Custom Combo (V-ISM)", "Same Punch + Kick"), ("Alpha Counter", "Block, Fwd + Punch + Kick"), ("Air Recovery", "2 Punches in the air")]},
 "dstlk": {"desc": "Gothic monster combat with chain combos, air blocking and EX specials featuring Morrigan, Demitri and Felicia.",
   "moves": [("Soul Fist", "Down, Fwd + Punch"), ("Chain Combo", "Light, Medium, Heavy"), ("EX Special", "Special + two buttons")]},
 "avsp": {"desc": "Predator Warrior, Predator Hunter, Major Schaefer and Linn Kurosawa fight to end a Xenomorph infestation.",
   "moves": [("Ranged Attack", "Shoot button"), ("Rising Slash", "Down, Up + Attack"), ("Smart-Bomb Pulse", "Attack + Jump")]},
 "progear": {"desc": "A CAVE steampunk shooter where enemy bullets turn into showers of jewels.",
   "moves": [("Rapid Shot", "Tap Fire"), ("Focus Laser", "Hold Fire"), ("Jewel Cancel Bomb", "Bomb button")]},
 "sf2": {"desc": "The 1991 original that started the fighting-game boom: eight World Warriors and four bosses.",
   "moves": [("Hadoken", "Down, Fwd + Punch"), ("Shoryuken", "Fwd, Down, Fwd + Punch"), ("Sonic Boom", "Charge Back, Fwd + Punch"), ("Spinning Bird Kick", "Charge Down, Up + Kick")]},
 "puzzle_fighter": {"desc": "Falling-gem puzzle battles starring chibi Capcom fighters: build gem blocks, then smash them with crash gems.",
   "moves": [("Rotate Gems", "Punch buttons"), ("Fast Drop", "Down"), ("Crash Gem", "Match its colour")]},
}

for _n, _b in (("mshvsfu", "mshvsf"), ("sfz2alj", "sfz2al"), ("sfz3j", "sfa3"), ("sfa3max", "sfa3"), ("ssf2te", "ssf2t")):
    YEARS[_n] = YEARS[_b]
    if _b in BLURBS: BLURBS[_n] = BLURBS[_b]

BLURBS["ffex"] = dict(BLURBS["ffight"], desc="Final Fight with the Sega CD opening and extended ending added as native arcade scenes, plus a hidden stage select.")

BLURBS["cybotsex"] = dict(BLURBS.get("cybots", {}), desc="Cyberbots with a story mode, a new English dub and extra arcade content added to the CPS-2 fighter.")
YEARS["cybotsex"] = YEARS.get("cybots", 1995)

BLURBS["mshex"] = dict(BLURBS.get("msh", {}), desc="Marvel Super Heroes with a free-play Console mode, 13 fighters including Doctor Doom, Thanos and Anita, and four colors each.")
YEARS["mshex"] = YEARS.get("msh", 1995)

BLURBS["dstlkex"] = dict(BLURBS.get("dstlk", {}), desc="Darkstalkers with a Console mode, playable Huitzil and Pyron, restored animations and eight palettes per fighter.")
YEARS["dstlkex"] = YEARS.get("dstlk", 1994)

BLURBS["mshvsfex"] = dict(BLURBS.get("mshvsf", {}), desc="Marvel vs. Street Fighter with Norimaro, Cyber-Akuma and Apocalypse, hidden fighters on Start, any two-fighter team, extra colors and a Console mode.")
YEARS["mshvsfex"] = YEARS.get("mshvsf", 1997)

BLURBS["sfaex"] = dict(BLURBS.get("sfa", {}), desc="Street Fighter Alpha with Akuma, Dan, M. Bison and Random, six colors each, a Console mode with training, Dramatic Battle and survival, and extra speeds.")
YEARS["sfaex"] = YEARS.get("sfa", 1995)

BLURBS["sfa2ex"] = dict(BLURBS.get("sfz2al", {}), desc="Street Fighter Alpha 2 with Cammy and Random, EX Akuma and EX Cammy, every secret unlocked, and a Console mode with training, Dramatic Battle and survival.")
YEARS["sfa2ex"] = YEARS.get("sfz2al", 1996)

BLURBS["ssf2ex"] = dict(BLURBS.get("ssf2t", {}), desc="Super Turbo with Akuma, Shin Akuma and Ten Akuma, a random select, the bonus stages back, extra colors for everyone, and a Console mode with versus and training.")
YEARS["ssf2ex"] = YEARS.get("ssf2t", 1994)

BLURBS["xmvsfex"] = dict(BLURBS.get("xmvsf", {}), desc="X-Men vs. Street Fighter with a playable Apocalypse, Akuma on the select screen, extra colors for everyone, restored English text, and a Console mode with versus and training.")
YEARS["xmvsfex"] = YEARS.get("xmvsf", 1996)

BLURBS["nw2arr"] = dict(BLURBS.get("vhunt2", {}), desc="Vampire Hunter 2 with Jedah, Lilith, Q-Bee, B.B. Hood and Dee, the Arrange edition's game system, and a NIGHTMARE difficulty.")
YEARS["nw2arr"] = YEARS.get("vhunt2", 1997)

YEARS["mvscu"] = YEARS["mvsc"]
if "mvsc" in BLURBS: BLURBS["mvscu"] = BLURBS["mvsc"]

YEARS["mvsca"] = YEARS["mvsc"]
if "mvsc" in BLURBS: BLURBS["mvsca"] = BLURBS["mvsc"]
