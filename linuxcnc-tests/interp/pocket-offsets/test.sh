#!/bin/bash
rs274 -g -i test.ini -t test.tbl test.ngc | awk '{$1=""; print}' | sed 's/-0\.0000/0.0000/g'
result=${PIPESTATUS[0]}
if (( result != 0 )); then
    exit "$result"
fi

# POCKETS without [POCKET_<n>] sections changes nothing: no pocket part,
# only the tools' own offsets
sed '/^\[POCKET_1\]/,$d' test.ini > no-pocket-sections.ini
out=$(rs274 -g -i no-pocket-sections.ini -t test.tbl test.ngc 2>&1)
if grep -q "pocket" <<<"$(grep USE_TOOL_LENGTH_OFFSET <<<"$out")"; then
    echo "no-pocket-sections.ini: a pocket offset was applied" >&2
    exit 1
fi
if ! grep -q "USE_TOOL_LENGTH_OFFSET(10.0000 0.0000 20.1000, 0.0000 0.0000 0.0000, 0.0000 0.0000 0.0000)" <<<"$out"; then
    echo "no-pocket-sections.ini: T1 M6 did not apply its own offset" >&2
    echo "$out" >&2
    exit 1
fi

# An INI file whose pocket offsets cannot be used is refused at startup,
# with the reason
refused() {
    local name=$1 reason=$2
    if out=$(rs274 -g -i "$name.ini" -t test.tbl test.ngc 2>&1); then
        echo "$name.ini: not refused" >&2
        exit 1
    fi
    if ! grep -qF -- "$reason" <<<"$out"; then
        echo "$name.ini: refused without '$reason'" >&2
        echo "$out" >&2
        exit 1
    fi
}
sed 's/^POCKETS = 4$/POCKETS = 1/' test.ini > pocket-out-of-range.ini
refused pocket-out-of-range "[POCKET_2]: not a pocket"
sed 's/^\[POCKET_2\]$/[POCKET_0]/' test.ini > pocket-zero.ini
refused pocket-zero "[POCKET_0]: not a pocket"
sed 's/^Z_OFFSET = 3$/Z_OFFSET = 3mm/' test.ini > value-not-a-number.ini
refused value-not-a-number "[POCKET_1]: Z_OFFSET must be a number, not 3mm"
sed 's/^Z_OFFSET = -50$/ZOFFSET = -50/' test.ini > unknown-key.ini
refused unknown-key "[POCKET_2]: unknown key ZOFFSET"
sed '/^POCKETS = 4$/d' test.ini > pockets-missing.ini
refused pockets-missing "needs [EMCIO]POCKETS"
sed 's/^POCKETS = 4$/POCKETS = four/' test.ini > pockets-not-a-number.ini
refused pockets-not-a-number "[EMCIO]POCKETS must be a number of pockets"
sed 's/^RANDOM_TOOLCHANGER = 0$/RANDOM_TOOLCHANGER = 1/' test.ini > random-changer.ini
refused random-changer "need a non-random tool changer"
rm -f ./*-*.ini

# A tool whose P is past [EMCIO]POCKETS would get no pocket offset and cut
# off by one: every command that applies or stores its offset stops with the
# reason, and M6 and M61 before the change
printf 'T1 P1 Z+20\nT6 P9 Z+6\n' > pocket-past.tbl
past() {
    local program=$1
    printf 'g21\n%s\nm2\n' "$program" > pocket-past.ngc
    if out=$(rs274 -g -i test.ini -t pocket-past.tbl pocket-past.ngc 2>&1); then
        echo "'$program' with T6 in pocket 9 of 4: not refused" >&2
        exit 1
    fi
    if ! grep -qF "Tool 6 is in pocket 9, but [EMCIO]POCKETS = 4 gives pockets 1 to 4" <<<"$out"; then
        echo "'$program': refused without the reason" >&2
        echo "$out" >&2
        exit 1
    fi
    if grep -qE "CHANGE_TOOL|USE_TOOL_LENGTH_OFFSET|SET_TOOL_TABLE_ENTRY" <<<"$out"; then
        echo "'$program': refused after changing the tool or its offset" >&2
        echo "$out" >&2
        exit 1
    fi
}
past "t6 m6"
past "m61 q6"
past "g43 h6"
past "g10 l10 p6 z0"
past "g10 l11 p6 z0"
rm -f pocket-past.tbl pocket-past.ngc
