# Helping

**Testing is the most useful thing right now.** Everything so far was tested on an RG CubeXX with Knulli. If you have another H700 handheld or another firmware, open a [test report](../../issues/new/choose), also when all went well.

**Bugs:** say which handheld, which firmware and which game, what happened, and attach the log:
- Wii games: `h700-ports/<game>/log.txt`
- Nintendo 3DS games: `h700-ports/pocket-native/games/<title ID>/data/log.txt`

Reports are public. Look through the log first and take out what is personal, such as names, network addresses or the numbers of devices; after a crash the 3DS log ends with lines of the system's own log. Please do not attach game files.

**Code:** pull requests are welcome.
- Changes to the engine in `engine/` should also help upstream; say where a change comes from.
- Measure speed on the handheld at its normal 1.5 GHz and give the numbers before and after.
- No game files, artwork, shader caches, recorded profiles or code taken from a game.
- By contributing you agree to the license of the folder you change (GPL-3.0 unless it says otherwise).
