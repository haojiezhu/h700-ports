"""Pocket Native's power.sh raised the CPU's limit to the hardware's maximum and left it there after the game:
on the H700 under Knulli that is 1704 MHz instead of the 1512 the system sets at boot. Now the limit stays the
system's own (the owner's overclock setting included); only saver lowers it, and normal puts it back.
The GPU's max_freq can read 0 (no limit) there: its top speed then comes from the list, or it stays at 240 MHz.
The note of what the system had goes once it is all put back. run.sh, when it is ended, ends the game and cleans up.
Usage: patch_power.py <pocket-native folder>"""
import os, sys
if len(sys.argv) != 2: sys.exit(__doc__)
for name in ("power.sh", "run.sh"):
    p = os.path.join(sys.argv[1], name)
    t = open(p, encoding="utf-8").read()
    def sub(a, b):
        global t
        assert t.count(a) == 1, (p, t.count(a), a[:60])
        t = t.replace(a, b)
    if name == "run.sh":
        # (bash runs a trap only once the program in front has ended: the game runs beside it)
        sub('[ -n "$es" ] && kill -STOP $es\n', """ended="" pid=""
trap 'ended=1; [ -z "$pid" ] || { kill "$pid"; { sleep 5; kill -9 "$pid"; } & } 2>/dev/null' HUP INT TERM
[ -n "$es" ] && kill -STOP $es
""")
        sub("""    "$dir/pocket-native" "$rom" > "$data/log.txt" 2>&1
    status=$?
    [ $status -eq 3 ] || break
""", """    [ -z "$ended" ] || break
    "$dir/pocket-native" "$rom" > "$data/log.txt" 2>&1 &
    pid=$!
    while wait "$pid"; status=$?; kill -0 "$pid" 2>/dev/null; do :; done
    pid=""
    [ $status -eq 3 ] || break
""")
        open(p, "w", encoding="utf-8", newline="\n").write(t)
        print("patched", p)
        continue
    sub('$(governor "$gpu" min_freq)" > "$saved"', '$(governor "$gpu" min_freq) $(governor "$cpu" scaling_max_freq)" > "$saved"')
    sub('''    *) [ -f "$saved" ] || exit 0; governors=$(cat "$saved"); rm -f "$saved" ;;
esac
''', '''    *) [ -f "$saved" ] || exit 0; governors=$(cat "$saved") ;;
esac
# the CPU's limit as the system had it: saver lowers it, nothing raises it
limit=$(cut -d' ' -f5 "$saved")
''')
    sub('[ "$1" = saver ] && set_to "$cpu/scaling_max_freq" 1200000', '[ "$1" = saver ] && [ "${limit:-0}" -gt 1200000 ] 2>/dev/null && set_to "$cpu/scaling_max_freq" 1200000')
    sub("# what took, for the game's log\n", """back() { [ "${3:--}" = - ] || [ "$(governor "$1" "$2")" = "$3" ]; }
[ "$1" = normal ] && back "$cpu" scaling_governor "$2" && back "$gpu" governor "$3" && back "$dmc" governor "$4" && back "$gpu" min_freq "$5" &&
    back "$cpu" scaling_max_freq "$limit" && rm -f "$saved"
# what took, for the game's log
""")
    sub('set_to "$cpu/scaling_max_freq" "$(cat "$cpu/cpuinfo_max_freq")"', '[ "${limit:--}" = - ] || set_to "$cpu/scaling_max_freq" "$limit"')
    sub('set_to "$gpu/min_freq" "$(cat "$gpu/max_freq" 2>/dev/null)"', 'set_to "$gpu/min_freq" "$(top_speed)"')
    sub("""# the governors the system had""", """# a max_freq of 0 is no limit: the top speed is the list's highest then
top_speed() {
    top=$(cat "$gpu/max_freq" 2>/dev/null)
    [ "${top:-0}" = 0 ] && top=$(tr ' ' '\\n' < "$gpu/available_frequencies" 2>/dev/null | sort -n | tail -n 1)
    echo "$top"
}

# the governors the system had""")
    open(p, "w", encoding="utf-8", newline="\n").write(t)
    print("patched", p)
