# Updating Petari

The submodule is an unmodified upstream checkout. Compatibility changes are
ordered Git patches listed in `patches/petari/series`; new platform code lives
outside that tree. Never edit the generated source as a durable change.

To update, move the submodule and `third_party/petari.lock.json` to the same
commit, then rebase the patches against the new source. Review every conflict and
any changed data or platform contract. Preparation checks patch preimages and
does not use whitespace relaxation, rejected hunks or a PowerPC object fallback.
The normal build uses the pinned revision and fetches nothing.

Upstream commit titles such as "cleanup" can still change behaviour, so compare
the generated code of the functions the patches touch, run the host tests, and
play through the title screen, a galaxy and the Comet Observatory on a handheld.
Commit the pin, lock and rebased patches together.

Preparation writes Petari's Shift-JIS narrow strings as octal escapes in the
generated sources. The original build uses sjiswrap; without it, UTF-8 host
strings miss the game's table entries. Unicode-prefixed literals and comments
stay unchanged.
