#!/usr/bin/env python3
"""install.py [--userdata /userdata] [--overwrite]: gives the native ports their own sections in the menu.

Run it on the handheld, with the launchers in roms/ports. It moves our launchers into roms/wii and roms/3ds (a newer one
replaces the one there), gives a Halo in roms/ports an entry in the Xbox section, and puts the sections' configuration, titles,
descriptions, box art and logos in place. The artwork comes from the libretro-thumbnails project (art.txt). What a game's entry
in Ports or in its section already says stays, unless --overwrite is given; a file that is changed is kept beside the new one
as .bak. The launchers in roms/ports go last, once everything else is done. Restart EmulationStation afterwards."""
import argparse, os, shutil, sys, urllib.parse, urllib.request
import xml.etree.ElementTree as ET

here = os.path.dirname(os.path.abspath(__file__))
ap = argparse.ArgumentParser(); ap.add_argument('--userdata', default='/userdata'); ap.add_argument('--overwrite', action='store_true', help='replace titles, descriptions and artwork that are there')
a = ap.parse_args()

# launcher name: (section, description, release date, developer, publisher, genre, players)
GAMES = {
    'Super Mario Galaxy': ('wii', "Bowser has lifted Princess Peach's castle into space. Run, jump and spin from planet to planet, each with its own "
        "gravity, and gather the Power Stars that bring her back. Runs natively on this handheld.",
        '20071112', 'Nintendo', 'Nintendo', 'Platform', '1'),
    'New Super Mario Bros. Wii': ('wii', "Mario, Luigi and two Toads chase the Koopalings through eight worlds of classic side-scrolling levels, with "
        "propeller and penguin suits and Yoshi along for the ride. Runs natively on this handheld.",
        '20091115', 'Nintendo', 'Nintendo', 'Platform', '1-4'),
    'Super Smash Bros. Brawl': ('wii', "Mario, Link, Kirby, Pikachu, Sonic and the rest of the all-star cast knock each other off the stage, alone or "
        "with friends. Runs natively on this handheld.",
        '20080309', 'Sora', 'Nintendo', 'Fighting', '1-4'),
    'Mario Kart 7': ('3ds', "Race on land, under water and through the air: karts now glide and dive, and are built from the parts you choose. "
        "32 tracks and the battle arenas. Runs natively on this handheld.",
        '20111204', 'Nintendo', 'Nintendo', 'Racing', '1'),
    'Super Mario 3D Land': ('3ds', "Mario's first true 3D platformer made for a handheld: short, inventive levels, the Tanooki suit and a second set of "
        "worlds after the first. Runs natively on this handheld.",
        '20111113', 'Nintendo', 'Nintendo', 'Platform', '1'),
    'Halo': ('xbox', "Master Chief's first fight, running natively on this handheld: the whole campaign, online multiplayer and co-op, Bot Match and "
        "the spawn menu.",
        '20011115', 'Bungie', 'Microsoft Game Studios', 'Shooter / FPV', '1-16'),
}
TITLES = {'Halo': 'Halo: Combat Evolved'}

def fetch(address):
    """A file of libretro-thumbnails; a picture that is a link to another one holds that one's name."""
    for _ in range(4):
        data = urllib.request.urlopen('https://raw.githubusercontent.com/libretro-thumbnails/' + urllib.parse.quote(address), timeout=40).read()
        if data[:4] == b'\x89PNG': return data
        if len(data) > 300: break
        address = address.rsplit('/', 1)[0] + '/' + data.decode('utf-8').strip()
    raise ValueError('not a picture: ' + address)

art = {}
for line in open(os.path.join(here, 'art.txt'), encoding='utf-8'):
    if line.strip() and not line.startswith('#'):
        section, rest = line.split(' ', 1); name, address = rest[1:].split('" ', 1); art[section, name] = address.strip()

def replace(path, data):
    """Writes a file whole or not at all; the earlier one stays beside it as .bak."""
    old = open(path, 'rb').read() if os.path.exists(path) else None
    if old == data: return False
    if old is not None: shutil.copyfile(path, path + '.bak')
    with open(path + '.new', 'wb') as f: f.write(data); f.flush(); os.fsync(f.fileno())
    os.replace(path + '.new', path); return True

def read_list(section):
    """The entries of a section's gamelist.xml, which must be readable before anything is changed."""
    path = os.path.join(roms, section, 'gamelist.xml')
    if not os.path.exists(path): return ET.Element('gameList')
    try: return ET.parse(path).getroot()
    except ET.ParseError as e: sys.exit('%s is damaged (%s). Nothing was changed; repair or delete it first.' % (path, e))

def bring(game, entry, folder):
    """What the Ports section knew about a game (title, artwork, favourite, times played) comes along, its pictures too."""
    for e in entry:
        if e.tag == 'path' or not e.text or game.findtext(e.tag): continue
        text = e.text
        if text.startswith('./'):
            source = os.path.join(roms, 'ports', text)
            if not os.path.isfile(source): continue
            text = './images/' + os.path.basename(text); target = os.path.join(folder, text)
            if not os.path.exists(target): replace(target, open(source, 'rb').read())
        there = game.find(e.tag)
        (ET.SubElement(game, e.tag) if there is None else there).text = text

roms = os.path.join(a.userdata, 'roms'); config = os.path.join(a.userdata, 'system/configs/emulationstation'); os.makedirs(config, exist_ok=True)
sections = sorted({g[0] for g in GAMES.values()}); lists = {section: read_list(section) for section in sections + ['ports']}
earlier = {g.findtext('path'): g for g in lists['ports'].findall('game')}
found, moved = False, []
for section in sections:
    folder = os.path.join(roms, section); here_now = []
    for name in [n for n, g in GAMES.items() if g[0] == section]:
        old, new = os.path.join(roms, 'ports', name + '.sh'), os.path.join(folder, name + '.sh')
        if os.path.exists(old):
            launcher = open(old, 'rb').read()
            if name == 'Halo':   # its own installation, with its folder beside the launcher: that stays, and is started from here
                launcher = b'#!/bin/bash\nexec bash "%s" "$@"\n' % old.encode()
            elif b'h700-ports' not in launcher: print('%s is not our launcher, left alone' % old); continue
            else: moved.append(old)
            os.makedirs(folder, exist_ok=True); replace(new, launcher)
            try: os.chmod(new, 0o755)
            except OSError: pass   # (exFAT has no such thing)
        if os.path.exists(new): here_now.append(name)
    if not here_now: continue
    found = True; os.makedirs(os.path.join(folder, 'images'), exist_ok=True)
    root = lists[section]; before = ET.tostring(root); games = {g.findtext('path'): g for g in root.findall('game')}
    for name in here_now:
        _, desc, date, developer, publisher, genre, players = GAMES[name]
        game = games.get('./%s.sh' % name)
        if game is None: game = ET.SubElement(root, 'game'); ET.SubElement(game, 'path').text = './%s.sh' % name
        if './%s.sh' % name in earlier: bring(game, earlier['./%s.sh' % name], folder)
        fields = dict(name=TITLES.get(name, name), desc=desc, releasedate=date + 'T000000', developer=developer, publisher=publisher, genre=genre, players=players)
        for tag, file in (('image', name + '.png'), ('marquee', name + '-logo.png')):
            if game.findtext(tag) and not a.overwrite: continue
            target = os.path.join(folder, 'images', file)
            if not os.path.exists(target) and (section, file) in art:
                try: replace(target, fetch(art[section, file]))
                except Exception as e: print('%s: no %s (%s)' % (name, tag, e), file=sys.stderr)
            if os.path.exists(target): fields[tag] = './images/' + file
        for tag, text in fields.items():
            e = game.find(tag)
            if e is None: e = ET.SubElement(game, tag)
            elif e.text and not a.overwrite: continue
            e.text = text
        print('%s: %s' % (section, game.findtext('name')))
    if ET.tostring(root) != before:
        ET.indent(root, '\t'); replace(os.path.join(folder, 'gamelist.xml'), ET.tostring(root, encoding='utf-8', xml_declaration=True))
if not found: sys.exit('No launcher of ours is in %s/ports, wii, 3ds or xbox. Copy them to roms/ports first.' % roms)
replace(os.path.join(config, 'es_systems_h700.cfg'), open(os.path.join(here, 'es_systems_h700.cfg'), 'rb').read())
for old in moved: os.remove(old)   # (only now that the new sections are complete)
print('Restart EmulationStation to see the sections.')
