# h700.sh: what the launchers of all H700 ports share. Source it, then: h700_run <name> <program> [arguments]
# Fast clocks while the game runs (the CPU's own top speed, never more), the battery saver held off, the handheld's own
# controls for SDL, FN (Menu) + Start to quit, and everything put back at the end.

h700_common="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
h700_cpu=${H700_CPU:-/sys/devices/system/cpu/cpufreq/policy0/scaling_governor}
h700_gpu=${H700_GPU:-/sys/class/devfreq/gpu}
h700_state=${H700_STATE:-/var/run}
h700_saved=$h700_state/h700-port-clocks   # a folder: one file per setting we changed, holding what it was

# h700_set <name> <file> <value>: changes a setting once what it was is noted, and only then. A note that is still there after
# h700_restore holds the real value of a setting that could not be put back: it stays, and so does the setting.
h700_set() {
	local was; [ ! -e "$h700_saved/$1" ] || return 0
	was=$(cat "$2" 2>/dev/null)
	[ -n "$was" ] && [ -n "$3" ] || return 0
	mkdir -p "$h700_saved" && printf '%s\n%s\n' "$2" "$was" > "$h700_saved/$1" && sync "$h700_saved/$1" 2>/dev/null
	[ "$(sed -n 2p "$h700_saved/$1" 2>/dev/null)" = "$was" ] || { echo "$1: left alone, its value could not be noted"; return 0; }
	{ echo "$3" > "$2"; } 2>/dev/null
}

# Puts every noted setting back. A note goes once its setting is back; what fails is tried again at the next launch.
h700_restore() {
	local note file was
	for note in "$h700_saved"/*; do
		[ -f "$note" ] || continue
		{ read -r file; read -r was; } < "$note"
		{ echo "$was" > "$file"; } 2>/dev/null
		[ "$(cat "$file" 2>/dev/null)" = "$was" ] && rm -f "$note"
	done
	rmdir "$h700_saved" 2>/dev/null
	rm -f "$h700_state/battery-saver/h700-port.pause"
}

# The GPU's governor leaves it at the lowest of its steps (240 of 696 MHz) during games: hold the top one.
h700_fast() {
	h700_set cpu "$h700_cpu" performance
	h700_set gpu "$h700_gpu/min_freq" "$(tr ' ' '\n' < "$h700_gpu/available_frequencies" 2>/dev/null | sort -n | tail -n 1)"
	mkdir -p "$h700_state/battery-saver" && touch "$h700_state/battery-saver/h700-port.pause"
}

# The handheld's number of analog sticks, for games that play differently without them. Unknown models say nothing.
h700_sticks() {
	local model; model=$(cat /boot/boot/knulli.board /boot/boot/batocera.board 2>/dev/null; { tr -d '\0' < /proc/device-tree/model; } 2>/dev/null)
	case "$(echo "$model" | tr 'A-Z ()' 'a-z-  ')" in
	*rg34xx-sp* | *rg34xxsp*) echo 2 ;;
	*rg28xx* | *rg34xx* | *rg35xx-sp* | *rg35xxsp* | *rg35xx-plus* | *rg35xx-2024* | *rg-sp*) echo 0 ;;
	*rg40xx-v* | *rg40xxv*) echo 1 ;;
	esac
}

h700_run() {
	local name=$1 game combo code; shift
	[ -f "$1" ] || { echo "$name: $(pwd)/$1 is missing"; return 1; }
	# one game at a time: a second start would note the fast clocks as the normal ones
	exec 9> "$h700_state/h700-port.lock"
	if command -v flock > /dev/null && ! flock -n 9; then echo "$name: another game is still running"; return 1; fi
	h700_restore   # a launcher that was killed outright left its notes
	trap 'h700_restore' EXIT
	trap 'kill "$game" 2>/dev/null; wait "$game" 2>/dev/null; exit 143' HUP INT TERM
	h700_fast
	[ -n "$ANALOG_STICKS" ] || ANALOG_STICKS=$(h700_sticks)
	[ -n "$ANALOG_STICKS" ] && export ANALOG_STICKS
	sh "$h700_common/stick_fix.sh" 9>&-
	export XDG_RUNTIME_DIR="${XDG_RUNTIME_DIR:-/var/run}"
	[ -n "$SDL_GAMECONTROLLERCONFIG" ] || SDL_GAMECONTROLLERCONFIG="$(python3 "$h700_common/sdl_mapping.py" 2>/dev/null)"
	export SDL_GAMECONTROLLERCONFIG
	chmod +x "$1" 2>/dev/null
	: > log.txt   # (both add to it: neither writes over the other's lines)
	"$@" >> log.txt 2>&1 9>&- &
	game=$!
	python3 "$h700_common/exit_combo.py" "$game" >> log.txt 2>&1 9>&- &
	combo=$!
	wait "$game"; code=$?
	kill "$combo" 2>/dev/null
	# FN + Start ends it with SIGTERM, which the games take as a normal end
	[ $code = 143 ] && code=0
	[ $code = 0 ] || echo "$name ended with code $code: see $(pwd)/log.txt"
	return $code
}

# h700_disc: the name of the disc image in the game's folder.
h700_disc() {
	local f
	for f in disc.rvz disc.wia; do [ -f "$f" ] && { echo "$f"; return 0; }; done
	echo "$(pwd): no disc.rvz here" >&2; echo disc.rvz
}
